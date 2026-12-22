#include "dyna-nat.h"

#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NET)

#include "core/dyn-prng.h"
#include "core/dyn-timer.h"
#include "core/dyn-tokbucket.h"

#define RL_MIN_SLOTS 8u
#define RL_MAX_SLOTS (1u << 20)
#define RL_DEFAULT_SLOTS 1024u
#define RL_SCALE DYN_TB_SCALE

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

static const char* const dyn_rl_keys[] = {
    "tokensPerSec",
    "refill",
    "burst",
    "capacity",
    "grow",
    "slots",
};

typedef struct {
    uint64_t key;
    int64_t tokens;
    uint64_t last_ms;
    int used;
} rl_slot_t;

typedef struct {
    rl_slot_t* slots;
    uint32_t n_slots;
    uint32_t n_used;
    uint32_t rate;
    int64_t burst;
    uint64_t allowed, denied;
    uint32_t grew;
    int grow;
    uint64_t k0, k1;
} dyn_rl_t;

static JSClassID dyn_rl_class_id;

static void dyn_rl_free(void* native)
{
    dyn_rl_t* R = (dyn_rl_t*)native;
    if (!R)
        return;
    free(R->slots);
    free(R);
}

static void dyn_rl_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    dyn_rl_free(JS_GetOpaque(val, dyn_rl_class_id));
}

static const JSClassDef dyn_rl_class = {
    "RateLimiter",
    .finalizer = dyn_rl_finalizer,
};

#define RL_ROTL(x, b) (((x) << (b)) | ((x) >> (64 - (b))))
#define RL_SIPROUND           \
    do {                      \
        v0 += v1;             \
        v1 = RL_ROTL(v1, 13); \
        v1 ^= v0;             \
        v0 = RL_ROTL(v0, 32); \
        v2 += v3;             \
        v3 = RL_ROTL(v3, 16); \
        v3 ^= v2;             \
        v0 += v3;             \
        v3 = RL_ROTL(v3, 21); \
        v3 ^= v0;             \
        v2 += v1;             \
        v1 = RL_ROTL(v1, 17); \
        v1 ^= v2;             \
        v2 = RL_ROTL(v2, 32); \
    } while (0)

static uint64_t rl_hash(const dyn_rl_t* R, const char* s, size_t n)
{
    uint64_t v0 = R->k0 ^ 0x736f6d6570736575ULL;
    uint64_t v1 = R->k1 ^ 0x646f72616e646f6dULL;
    uint64_t v2 = R->k0 ^ 0x6c7967656e657261ULL;
    uint64_t v3 = R->k1 ^ 0x7465646279746573ULL;
    uint64_t b = (uint64_t)n << 56, m;
    const unsigned char* p = (const unsigned char*)s;
    size_t i, left = n & 7;

    for (i = 0; i + 8 <= n; i += 8) {
        memcpy(&m, p + i, 8);
        v3 ^= m;
        RL_SIPROUND;
        v0 ^= m;
    }
    for (m = 0; left; left--)
        m |= (uint64_t)p[i + left - 1] << (8 * (left - 1));
    b |= m;
    v3 ^= b;
    RL_SIPROUND;
    v0 ^= b;
    v2 ^= 0xff;
    RL_SIPROUND;
    RL_SIPROUND;
    RL_SIPROUND;
    b = v0 ^ v1 ^ v2 ^ v3;
    return b ? b : 1;
}

static int rl_grow(dyn_rl_t* R);

static rl_slot_t* rl_find_live(dyn_rl_t* R, uint64_t key)
{
    uint32_t mask = R->n_slots - 1;
    uint32_t i = (uint32_t)key & mask;
    uint32_t start = i;

    do {
        rl_slot_t* s = &R->slots[i];
        if (!s->used)
            return NULL;
        if (s->key == key)
            return s;
        i = (i + 1) & mask;
    } while (i != start);
    return NULL;
}

static void rl_remove(dyn_rl_t* R, rl_slot_t* s)
{
    uint32_t mask = R->n_slots - 1;
    uint32_t j = (uint32_t)(s - R->slots);

    j = (j + 1) & mask;
    memset(s, 0, sizeof(*s));
    R->n_used--;
    while (R->slots[j].used) {
        rl_slot_t t = R->slots[j];
        uint32_t h = (uint32_t)t.key & mask;
        uint32_t k = h;

        memset(&R->slots[j], 0, sizeof(t));
        while (R->slots[k].used)
            k = (k + 1) & mask;
        R->slots[k] = t;
        j = (j + 1) & mask;
    }
}

static int64_t rl_level(const dyn_rl_t* R, const rl_slot_t* s, uint64_t now)
{
    return dyn_tb_refill(s->tokens, R->burst, R->rate, s->last_ms, now);
}

static rl_slot_t* rl_slot(dyn_rl_t* R, uint64_t key, uint64_t now)
{
    rl_slot_t* s = NULL;
    rl_slot_t* spare = NULL;
    int found;

    if (R->grow && R->n_used * 4 >= R->n_slots * 3)
        rl_grow(R);

    {
        uint32_t mask = R->n_slots - 1;
        uint32_t i = (uint32_t)key & mask;
        uint32_t start = i;

        do {
            rl_slot_t* t = &R->slots[i];
            if (!t->used || t->key == key) {
                s = t;
                break;
            }
            if (!spare && rl_level(R, t, now) >= R->burst)
                spare = t;
            i = (i + 1) & mask;
        } while (i != start);
        if (!s)
            s = spare;
        if (!s)
            return NULL;
    }

    found = s->used && s->key == key;
    if (found) {
        s->tokens = rl_level(R, s, now);
    } else {
        if (!s->used)
            R->n_used++;
        s->tokens = R->burst;
    }
    s->key = key;
    s->last_ms = now;
    s->used = 1;
    return s;
}

static int rl_grow(dyn_rl_t* R)
{
    uint32_t newn = R->n_slots << 1;
    rl_slot_t* ns;
    uint32_t i;

    if (newn > RL_MAX_SLOTS || newn <= R->n_slots)
        return 0;
    ns = (rl_slot_t*)calloc(newn, sizeof(*ns));
    if (!ns)
        return 0;
    for (i = 0; i < R->n_slots; i++) {
        rl_slot_t* s = &R->slots[i];
        uint32_t j;
        if (!s->used)
            continue;
        j = (uint32_t)s->key & (newn - 1);
        while (ns[j].used)
            j = (j + 1) & (newn - 1);
        ns[j] = *s;
    }
    free(R->slots);
    R->slots = ns;
    R->n_slots = newn;
    R->grew++;
    return 1;
}

static uint32_t rl_round_pow2(uint32_t v)
{
    uint32_t p = RL_MIN_SLOTS;
    while (p < v && p < RL_MAX_SLOTS)
        p <<= 1;
    return p;
}

static int rl_num(JSContext* ctx, JSValueConst v, int64_t* out, const char* what)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "RateLimiter: %s must be a number", what);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= -9007199254740991.0 && d <= 9007199254740991.0)) {
        JS_ThrowRangeError(ctx, "RateLimiter: %s must be a finite number within 2^53", what);
        return -1;
    }
    if (d != (double)(int64_t)d) {
        JS_ThrowRangeError(ctx, "RateLimiter: %s must be an integer", what);
        return -1;
    }
    return JS_ToInt64(ctx, out, v);
}

static int rl_cost(JSContext* ctx, JSValueConst v, int64_t* out)
{
    double d, x;
    int64_t n;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "RateLimiter: cost must be a number");
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (d - d != 0 || d < -9007199254740991.0) {
        JS_ThrowRangeError(ctx, "RateLimiter: cost must be a finite number within 2^53");
        return -1;
    }
    if (!(d >= 1)) {
        JS_ThrowRangeError(ctx, "allow(key, cost): cost must be at least 1");
        return -1;
    }
    if (d > 9007199254740991.0 / RL_SCALE) {
        *out = INT64_MAX;
        return 0;
    }
    x = d * RL_SCALE;
    n = (int64_t)x;
    if (x - (double)n > 1e-6)
        n++;
    *out = n;
    return 0;
}

static const char* rl_key(JSContext* ctx, JSValueConst v, size_t* n)
{
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "RateLimiter: key must be a string");
        return NULL;
    }
    return JS_ToCStringLen(ctx, n, v);
}

static JSValue dyn_rl_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dyn_rl_t* R;
    int64_t rate = 0, burst = -1, slots = RL_DEFAULT_SLOTS;
    int have_rate = 0, have_burst = 0;
    int grow = 0;
    JSValue v;

    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "new RateLimiter({tokensPerSec, burst?, "
                                      "slots?}): an options object is required");
    if (dyn_opts_strict(ctx, argv[0], dyn_rl_keys, countof(dyn_rl_keys)))
        return JS_EXCEPTION;

    v = JS_GetPropertyStr(ctx, argv[0], "tokensPerSec");
    if (JS_IsException(v))
        return JS_EXCEPTION;
    if (!JS_IsUndefined(v)) {
        if (rl_num(ctx, v, &rate, "tokensPerSec")) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        have_rate = 1;
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, argv[0], "refill");
    if (JS_IsException(v))
        return JS_EXCEPTION;
    if (!JS_IsUndefined(v)) {
        int64_t refill = 0;
        if (rl_num(ctx, v, &refill, "refill")) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        if (have_rate && refill != rate) {
            JS_FreeValue(ctx, v);
            return JS_ThrowTypeError(ctx,
                "RateLimiter: tokensPerSec and refill disagree");
        }
        rate = refill;
        have_rate = 1;
    }
    JS_FreeValue(ctx, v);
    if (!have_rate)
        return JS_ThrowTypeError(ctx, "RateLimiter: tokensPerSec (or refill) is required");
    if (rate <= 0 || rate > 1000000000)
        return JS_ThrowRangeError(ctx, "RateLimiter: tokensPerSec is 1 to 1e9");

    v = JS_GetPropertyStr(ctx, argv[0], "burst");
    if (JS_IsException(v))
        return JS_EXCEPTION;
    if (!JS_IsUndefined(v)) {
        if (rl_num(ctx, v, &burst, "burst")) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        have_burst = 1;
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, argv[0], "capacity");
    if (JS_IsException(v))
        return JS_EXCEPTION;
    if (!JS_IsUndefined(v)) {
        int64_t cap = 0;
        if (rl_num(ctx, v, &cap, "capacity")) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        if (have_burst && cap != burst) {
            JS_FreeValue(ctx, v);
            return JS_ThrowTypeError(ctx,
                "RateLimiter: burst and capacity disagree");
        }
        burst = cap;
        have_burst = 1;
    }
    JS_FreeValue(ctx, v);
    if (!have_burst)
        burst = rate;
    if (burst <= 0 || burst > 1000000000)
        return JS_ThrowRangeError(ctx, "RateLimiter: burst is 1 to 1e9");

    v = JS_GetPropertyStr(ctx, argv[0], "grow");
    if (JS_IsException(v))
        return JS_EXCEPTION;
    if (!JS_IsUndefined(v)) {
        if (!JS_IsBool(v)) {
            JS_FreeValue(ctx, v);
            return JS_ThrowTypeError(ctx, "RateLimiter: grow must be a boolean");
        }
        grow = JS_ToBool(ctx, v);
    }
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "slots");
    if (JS_IsException(v))
        return JS_EXCEPTION;
    if (!JS_IsUndefined(v) && rl_num(ctx, v, &slots, "slots")) {
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    if (slots < RL_MIN_SLOTS || slots > RL_MAX_SLOTS)
        return JS_ThrowRangeError(ctx, "RateLimiter: slots is %u to %u",
            RL_MIN_SLOTS, RL_MAX_SLOTS);

    R = (dyn_rl_t*)malloc(sizeof(*R));
    if (!R)
        return JS_ThrowOutOfMemory(ctx);
    memset(R, 0, sizeof(*R));
    R->n_slots = rl_round_pow2((uint32_t)slots);
    R->rate = (uint32_t)rate;
    R->burst = burst * RL_SCALE;
    R->grow = grow;
    if (dyn_os_entropy(&R->k0, sizeof R->k0) || dyn_os_entropy(&R->k1, sizeof R->k1)) {
        free(R);
        return JS_ThrowInternalError(ctx, "RateLimiter: no entropy for the hash key");
    }
    R->slots = (rl_slot_t*)calloc(R->n_slots, sizeof(*R->slots));
    if (!R->slots) {
        free(R);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, dyn_rl_class_id, R, dyn_rl_free);
}

static JSValue dyn_rl_allow(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dyn_rl_t* R;
    const char* key;
    size_t klen;
    rl_slot_t* s;
    int64_t cost_ms = RL_SCALE;

    R = (dyn_rl_t*)dyn_plain_get(ctx, this_val, dyn_rl_class_id);
    if (!R)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s(key): key is required",
            magic ? "tokens" : "allow");
    if (magic == 0 && argc > 1 && !JS_IsUndefined(argv[1])) {
        if (rl_cost(ctx, argv[1], &cost_ms))
            return JS_EXCEPTION;
    }
    key = rl_key(ctx, argv[0], &klen);
    if (!key)
        return JS_EXCEPTION;
    s = rl_slot(R, rl_hash(R, key, klen), dyn_timer_now_ms());
    JS_FreeCString(ctx, key);
    if (magic == 1)
        return JS_NewFloat64(ctx, s ? (double)s->tokens / RL_SCALE : 0.0);
    if (!s || cost_ms > R->burst || s->tokens < cost_ms) {
        R->denied++;
        return JS_NewBool(ctx, 0);
    }
    s->tokens -= cost_ms;
    R->allowed++;
    return JS_NewBool(ctx, 1);
}

static JSValue dyn_rl_reset(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_rl_t* R = (dyn_rl_t*)dyn_plain_get(ctx, this_val, dyn_rl_class_id);

    if (!R)
        return JS_EXCEPTION;
    if (argc < 1 || JS_IsUndefined(argv[0])) {
        memset(R->slots, 0, (size_t)R->n_slots * sizeof(*R->slots));
        R->n_used = 0;
        return JS_UNDEFINED;
    }
    {
        size_t klen;
        const char* key = rl_key(ctx, argv[0], &klen);
        rl_slot_t* s;
        if (!key)
            return JS_EXCEPTION;
        s = rl_find_live(R, rl_hash(R, key, klen));
        JS_FreeCString(ctx, key);
        if (s)
            rl_remove(R, s);
    }
    return JS_UNDEFINED;
}

static JSValue dyn_rl_get_stats(JSContext* ctx, JSValueConst this_val)
{
    dyn_rl_t* R = (dyn_rl_t*)dyn_plain_get(ctx, this_val, dyn_rl_class_id);
    JSValue o;

    if (!R)
        return JS_EXCEPTION;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
#define RSTAT(name, v)                                                          \
    if (JS_DefinePropertyValueStr(ctx, o, name, JS_NewInt64(ctx, (int64_t)(v)), \
            JS_PROP_C_W_E)                                                      \
        < 0) {                                                                  \
        JS_FreeValue(ctx, o);                                                   \
        return JS_EXCEPTION;                                                    \
    }
    RSTAT("allowed", R->allowed)
    RSTAT("denied", R->denied)
    RSTAT("slots", R->n_slots)
    RSTAT("live", R->n_used)
    RSTAT("grew", R->grew)
    RSTAT("tokensPerSec", R->rate)
    RSTAT("burst", R->burst / RL_SCALE)
#undef RSTAT
    return o;
}

static const JSCFunctionListEntry dyn_rl_proto[] = {
    JS_CFUNC_MAGIC_DEF("allow", 1, dyn_rl_allow, 0),
    JS_CFUNC_MAGIC_DEF("tokens", 1, dyn_rl_allow, 1),
    JS_CFUNC_DEF("reset", 0, dyn_rl_reset),
    JS_CGETSET_DEF("stats", dyn_rl_get_stats, NULL),
};

int dyn_ratelimit_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_plain_class(ctx, m, &dyn_rl_class_id, &dyn_rl_class,
        dyn_rl_proto,
        (int)(sizeof(dyn_rl_proto) / sizeof(dyn_rl_proto[0])),
        dyn_rl_ctor, "RateLimiter");
}

void dyn_ratelimit_add_exports(JSContext* ctx, JSModuleDef* m)
{
    JS_AddModuleExport(ctx, m, "RateLimiter");
}

#endif
