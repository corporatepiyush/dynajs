// covers: c:src/modules/structures/structures-topk.c c:src/modules/structures/structures-batch.c c:src/core/ds/ds-topk.c c:src/modules/structures/structures-ordered-map.c -- TopK binding seeds, add() atomicity and list()/OrderedMap result building under every allocation failure
// seeds: every TopK (constructor, clone, deserialize) draws its own index seed (one entropy draw per instance), so no
//        two TopKs and no TopK and a HyperLogLog whose .seed/serialize() disclose theirs share one (ds1c1 A1);
// add:   for every allocation failure point add() either returns the key victim() named or throws with the summary
//        bit-identical to before (the evicted string used to be built after the commit, ds1c1 A5);
// list:  TopK.list() and OrderedMap entries/rangeQuery/set/deserialize fail cleanly at every allocation (the outer push
//        used to free the row twice, ds1c1 A2: an ASan report under --san).
// Usage: test_structures_topk_native (run from the repo root; OOM_MAX=<n> bounds each sweep). Engine pools are off
// (DYNAJS_MALLOC_POOLS=0), so every engine allocation is a failure point on release as on san.
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "../lib/dyn-oomrt.h"
#include "core/ds/ds-alloc.h"
#include "core/ds/ds-topk.h"

extern JSClassID sdb_tk_class_id;

static int fails, checks;

#define CHECK(c, m)                         \
    do {                                    \
        checks++;                           \
        if (!(c)) {                         \
            fails++;                        \
            printf("  FAIL: %s\n", m);      \
        }                                   \
    } while (0)

static void* t_ds_malloc(size_t n)
{
    if (oomrt_fail_at > 0 && --oomrt_fail_at == 0) {
        oomrt_refused++;
        return NULL;
    }
    return malloc(n);
}

static void* t_ds_realloc(void* p, size_t n)
{
    if (oomrt_fail_at > 0 && --oomrt_fail_at == 0) {
        oomrt_refused++;
        return NULL;
    }
    return realloc(p, n);
}

static JSContext* t_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (!ctx)
        return NULL;
    js_nat_init_all(ctx);
    return ctx;
}

static JSContext* t_open(JSRuntime** prt)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx;
    if (!rt)
        return NULL;
    js_std_set_worker_new_context_func(t_ctx);
    js_std_init_handlers(rt);
    ctx = t_ctx(rt);
    if (!ctx)
        return NULL;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    *prt = rt;
    return ctx;
}

static void t_close(JSRuntime* rt, JSContext* ctx)
{
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

static int t_eval(JSContext* ctx, const char* src)
{
    JSValue v = JS_Eval(ctx, src, strlen(src), "<topk-native>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx);
        const char* s = JS_ToCString(ctx, e);
        printf("  eval threw: %s\n", s ? s : "?");
        if (s)
            JS_FreeCString(ctx, s);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, e);
        return -1;
    }
    JS_FreeValue(ctx, v);
    return 0;
}

static JSValue t_global(JSContext* ctx, const char* name)
{
    JSValue g = JS_GetGlobalObject(ctx), v = JS_GetPropertyStr(ctx, g, name);
    JS_FreeValue(ctx, g);
    return v;
}

static dyn_topk_t* t_topk(JSContext* ctx, const char* name)
{
    JSValue v = t_global(ctx, name);
    dyn_topk_t* t = (dyn_topk_t*)JS_GetOpaque(v, sdb_tk_class_id);
    JS_FreeValue(ctx, v);
    return t;
}

#define ST "import * as S from 'dyna:structures'; globalThis.S = S;\n"

static void case_seeds(void)
{
    JSRuntime* rt;
    JSContext* ctx = t_open(&rt);
    const char* names[] = { "a", "b", "c", "d", "e" };
    uint64_t seeds[5], hs = 0;
    int64_t h;
    JSValue hv;
    size_t i, j;
    int ok = 1;
    if (!ctx || t_eval(ctx, ST "const a = new S.TopK(4); a.add('x'); globalThis.a = a; globalThis.b = new S.TopK(4); globalThis.c = a.clone();"
                                " globalThis.d = S.TopK.deserialize(a.serialize()); globalThis.e = S.TopK.deserialize(a.serialize());"
                                " globalThis.hs = new S.HyperLogLog(10).seed;")) {
        CHECK(0, "seeds: setup");
        return;
    }
    for (i = 0; i < 5; i++) {
        dyn_topk_t* t = t_topk(ctx, names[i]);
        if (!t) {
            CHECK(0, "seeds: TopK opaque missing");
            ok = 0;
            break;
        }
        seeds[i] = t->seed;
    }
    hv = t_global(ctx, "hs");
    if (JS_ToBigInt64(ctx, &h, hv) == 0)
        hs = (uint64_t)h;
    JS_FreeValue(ctx, hv);
    for (i = 0; ok && i < 5; i++) {
        CHECK(seeds[i] != hs, "seeds: a TopK seed equals the HyperLogLog default seed (a shared, disclosed seed)");
        for (j = i + 1; j < 5; j++)
            CHECK(seeds[i] != seeds[j], "seeds: two TopK instances (constructor, clone or deserialize) share an index seed");
    }
    printf("  ok: seeds (5 TopK seeds distinct and none equal to a HyperLogLog default seed)\n");
    t_close(rt, ctx);
}

static long t_max(void)
{
    return getenv("OOM_MAX") ? atol(getenv("OOM_MAX")) : 200000;
}

static void case_add_oom(void)
{
    JSRuntime* rt;
    JSContext* ctx = t_open(&rt);
    dyn_topk_t *tk, keep;
    JSValue t, fn, key;
    long n, refused = 0, done = 0;
    if (!ctx || t_eval(ctx, ST "globalThis.t = new S.TopK(2); t.add('alpha-key-0123456789', 5); t.add('beta-key-0123456789', 3);")) {
        CHECK(0, "add oom: setup");
        return;
    }
    t = t_global(ctx, "t");
    fn = JS_GetPropertyStr(ctx, t, "add");
    key = JS_NewString(ctx, "gamma-key-0123456789");
    tk = (dyn_topk_t*)JS_GetOpaque(t, sdb_tk_class_id);
    if (!tk || dyn_topk_clone(&keep, tk, 1)) {
        CHECK(0, "add oom: clone");
        return;
    }
    for (n = 1; n < t_max() && !done; n++) {
        JSValue r;
        oomrt_fail_at = n;
        r = JS_Call(ctx, fn, t, 1, &key);
        oomrt_fail_at = 0;
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            refused++;
            CHECK(dyn_topk_equals(tk, &keep), "add oom: add() threw after changing the summary");
            if (!dyn_topk_equals(tk, &keep)) {
                printf("    at N=%ld\n", n);
                break;
            }
            continue;
        }
        {
            const char* s = JS_ToCString(ctx, r);
            CHECK(s && !strcmp(s, "beta-key-0123456789"), "add oom: add() did not return the evicted key");
            if (s)
                JS_FreeCString(ctx, s);
            else
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
        CHECK(dyn_topk_find(tk, "gamma-key-0123456789", 20) && !dyn_topk_find(tk, "beta-key-0123456789", 19), "add oom: eviction not applied");
        JS_FreeValue(ctx, r);
        done = 1;
    }
    CHECK(done && refused >= 2, "add oom: the sweep never reached a successful add after at least two refused allocations");
    printf("  ok: add oom (%ld refused points, unchanged each time, then success)\n", refused);
    dyn_topk_free(&keep);
    JS_FreeValue(ctx, key);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, t);
    t_close(rt, ctx);
}

static void sweep(const char* name, const char* setup, const char* obj, const char* method, const char* argsrc)
{
    JSRuntime* rt;
    JSContext* ctx = t_open(&rt);
    JSValue o, fn, args;
    JSValue av[2];
    int argc = 0, i;
    long n, refused = 0, done = 0;
    if (!ctx || t_eval(ctx, setup)) {
        printf("  FAIL: [%s] setup\n", name);
        fails++;
        return;
    }
    o = t_global(ctx, obj);
    fn = JS_GetPropertyStr(ctx, o, method);
    args = t_global(ctx, argsrc);
    if (JS_IsArray(ctx, args) > 0) {
        int64_t len = 0;
        JSValue lv = JS_GetPropertyStr(ctx, args, "length");
        if (JS_ToInt64(ctx, &len, lv))
            len = 0;
        JS_FreeValue(ctx, lv);
        for (i = 0; i < len && i < 2; i++)
            av[argc++] = JS_GetPropertyUint32(ctx, args, (uint32_t)i);
    }
    for (n = 1; n < t_max() && !done; n++) {
        JSValue r;
        oomrt_fail_at = n;
        r = JS_Call(ctx, fn, o, argc, av);
        oomrt_fail_at = 0;
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            refused++;
            continue;
        }
        JS_FreeValue(ctx, r);
        done = 1;
    }
    checks++;
    if (!done || refused < 1) {
        fails++;
        printf("  FAIL: [%s] sweep ended without success (refused %ld)\n", name, refused);
    } else {
        printf("  ok: [%s] %ld refused allocation points, then success\n", name, refused);
    }
    for (i = 0; i < argc; i++)
        JS_FreeValue(ctx, av[i]);
    JS_FreeValue(ctx, args);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, o);
    t_close(rt, ctx);
}

#define TK40 ST "globalThis.t = new S.TopK(48); for (let i = 0; i < 48; i++) t.add('key-' + i + '-0123456789', 1 + i); globalThis.none = [];"
#define OM30 ST "globalThis.m = new S.OrderedMap(); for (let i = 0; i < 40; i++) m.set('k' + String(i).padStart(3, '0'), { i });" \
                " globalThis.rq = ['k005', 'k035']; globalThis.none = []; globalThis.sv = ['fresh-key-0123456789', { v: 1 }];" \
                " globalThis.OM = S.OrderedMap; globalThis.ds = [m.serialize()];"

int main(void)
{
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    dyn_ds_set_allocator(t_ds_malloc, t_ds_realloc, NULL);
    case_seeds();
    case_add_oom();
    sweep("topk list", TK40, "t", "list", "none");
    sweep("ordered-map entries", OM30, "m", "entries", "none");
    sweep("ordered-map rangeQuery", OM30, "m", "rangeQuery", "rq");
    sweep("ordered-map set", OM30, "m", "set", "sv");
    sweep("ordered-map deserialize", OM30, "OM", "deserialize", "ds");
    printf("topk_native: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
