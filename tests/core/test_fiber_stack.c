// covers: c:src/dyna-fiber.inc.c c:src/vm/tailcall.inc.c c:src/builtins/builtin-iterator.c c:src/engine-internal.h -- a suspended fiber keeps its JS frames
// Each fiber has its own tail-call value stack (swapped at every resume, first chunk about 1 KB, doubling to 128 KB, unused
// chunks freed at suspension), so frames of a suspended fiber are never overwritten, whatever returns or resumes first. The
// C stack budget counts the frames of the resume chain below the fiber, so recursion through nested fibers still ends in a
// stack error. A prepared iterator-helper frame is used only by the value stack that built it. Each await has its own
// one-shot token: a patched then() cannot reach a finished fiber or feed a later await. The cases are embedded (run/aw/off
// are test natives over dyn_fiber_*); no clock. "model" runs random frame shapes with gate, pool and thread suspensions,
// nested fibers and throws against an iterative reference (DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS scales, DYN_FUZZ_ONLY=model
// or =oom or =end). Not covered under the switch interpreter: it has no value stack and nested fibers have no depth bound.
#include "dyna-nat.h"
#include "dyna-libc.h"
#include "../lib/dyn-fuzzkit.h"
#include "../lib/dyn-oomrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(CONFIG_TAILCALL_INTERP) && CONFIG_TAILCALL_INTERP
#define TAILCALL 1
#else
#define TAILCALL 0
#endif

static int fails, checks, armed, done;
static long live_blocks;
static fk_rng_t model_rng;

typedef struct {
    JSValue fn;
    int argc;
    int64_t n;
    int cls;
    JSValue argv[3];
} job_t;

static job_t* job_new(JSContext* ctx, JSValueConst fn, int argc, JSValueConst* argv)
{
    job_t* j = calloc(1, sizeof(*j));
    int i;
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    j->fn = JS_DupValue(ctx, fn);
    for (i = 0; i < argc && i < 3; i++)
        j->argv[j->argc++] = JS_DupValue(ctx, argv[i]);
    return j;
}

static void job_free(JSContext* ctx, job_t* j)
{
    int i;
    for (i = 0; i < j->argc; i++)
        JS_FreeValue(ctx, j->argv[i]);
    JS_FreeValue(ctx, j->fn);
    free(j);
}

static JSValue job_start(JSContext* ctx, DynFiberEntry* entry, job_t* j)
{
    JSValue p;
    if (!j)
        return JS_EXCEPTION;
    p = dyn_fiber_start(ctx, entry, j);
    if (JS_IsException(p))
        job_free(ctx, j);
    return p;
}

static JSValue run_entry(JSContext* ctx, void* arg)
{
    job_t* j = arg;
    JSValue r = JS_Call(ctx, j->fn, JS_UNDEFINED, j->argc, (JSValueConst*)j->argv);
    job_free(ctx, j);
    return r;
}

static JSValue js_run(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return job_start(ctx, run_entry, job_new(ctx, argv[0], argc - 1, argv + 1));
}

static JSValue await_entry(JSContext* ctx, void* arg)
{
    job_t* j = arg;
    JSValue r = dyn_fiber_await(ctx, JS_DupValue(ctx, j->fn));
    job_free(ctx, j);
    return r;
}

static JSValue js_await_only(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    return job_start(ctx, await_entry, job_new(ctx, argv[0], 0, NULL));
}

static JSValue call_then_await_entry(JSContext* ctx, void* arg)
{
    job_t* j = arg;
    JSValue r = JS_Call(ctx, j->fn, JS_UNDEFINED, 0, NULL);
    if (!JS_IsException(r)) {
        JS_FreeValue(ctx, r);
        r = dyn_fiber_await(ctx, JS_DupValue(ctx, j->argv[0]));
    }
    job_free(ctx, j);
    return r;
}

static JSValue js_call_then_await(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    return job_start(ctx, call_then_await_entry, job_new(ctx, argv[0], 1, argv + 1));
}

static void suspend(int cls)
{
    if (cls)
        dyn_fiber_offload_pool_slow(cls);
    else
        dyn_fiber_offload();
    dyn_fiber_onjs();
}

static JSValue bounce_entry(JSContext* ctx, void* arg)
{
    job_t* j = arg;
    int64_t i, sum = 0;
    for (i = 0; i < j->n; i++) {
        JSValue v, r;
        int64_t x;
        suspend(j->cls);
        v = JS_NewInt64(ctx, i);
        r = JS_Call(ctx, j->fn, JS_UNDEFINED, 1, (JSValueConst*)&v);
        if (JS_IsException(r) || JS_ToInt64(ctx, &x, r)) {
            job_free(ctx, j);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, r);
        sum += x;
    }
    job_free(ctx, j);
    return JS_NewInt64(ctx, sum);
}

static JSValue js_bounce(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t n;
    int32_t cls;
    job_t* j;
    (void)this_val;
    (void)argc;
    if (JS_ToInt64(ctx, &n, argv[1]) || JS_ToInt32(ctx, &cls, argv[2]))
        return JS_EXCEPTION;
    j = job_new(ctx, argv[0], 0, NULL);
    if (j) {
        j->n = n;
        j->cls = cls;
    }
    return job_start(ctx, bounce_entry, j);
}

static JSValue run_at_entry(JSContext* ctx, void* arg)
{
    job_t* j = arg;
    JSRuntime* rt = JS_GetRuntime(ctx);
    uintptr_t top, limit;
    JSValue r;
    JS_GetStackBounds(rt, &top, &limit);
    JS_SetStackBounds(rt, top, (uintptr_t)__builtin_frame_address(0) - (uintptr_t)j->n);
    r = JS_Call(ctx, j->fn, JS_UNDEFINED, 0, NULL);
    JS_SetStackBounds(rt, top, limit);
    job_free(ctx, j);
    return r;
}

static JSValue js_run_at(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t k;
    job_t* j;
    (void)this_val;
    (void)argc;
    if (JS_ToInt64(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    j = job_new(ctx, argv[1], 0, NULL);
    if (j)
        j->n = k;
    return job_start(ctx, run_at_entry, j);
}

static JSValue js_aw(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    return dyn_fiber_await(ctx, JS_DupValue(ctx, argv[0]));
}

static JSValue js_off(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t cls;
    (void)this_val;
    (void)argc;
    if (JS_ToInt32(ctx, &cls, argv[0]))
        return JS_EXCEPTION;
    suspend(cls);
    return JS_UNDEFINED;
}

static JSValue js_spin(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    return js_std_await(ctx, JS_DupValue(ctx, argv[0]));
}

static JSValue js_pending(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewBool(ctx, JS_HasException(ctx));
}

static JSValue js_gc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_UNDEFINED;
}

static JSValue js_rnd(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint32_t n;
    (void)this_val;
    (void)argc;
    if (JS_ToUint32(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, fk_below(&model_rng, n));
}

static JSValue js_rounds(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewUint32(ctx, (uint32_t)fk_iters(150));
}

static JSValue js_report(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    (void)this_val;
    (void)argc;
    checks++;
    if (JS_ToBool(ctx, argv[0]))
        return JS_UNDEFINED;
    fails++;
    s = JS_ToCString(ctx, argv[1]);
    if (!s)
        return JS_EXCEPTION;
    printf("FAIL: %s\n", s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_tally(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const name[] = { "await only", "call then await", "deep call then await", "one frame", "deep then one frame" };
    int i;
    (void)this_val;
    printf("test_fiber_stack bytes per suspended fiber:");
    for (i = 0; i < argc && i < 5; i++) {
        double d;
        if (JS_ToFloat64(ctx, &d, argv[i]))
            return JS_EXCEPTION;
        printf(" %s %.0f%s", name[i], d, i + 1 < argc ? "," : "\n");
    }
    return JS_UNDEFINED;
}

static JSValue js_done(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    done++;
    return JS_UNDEFINED;
}

static int handler(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (!armed)
        return 0;
    armed = 0;
    return 1;
}

static JSValue js_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    armed = 1;
    return JS_UNDEFINED;
}

static JSValue js_usage(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSMemoryUsage u;
    (void)this_val;
    (void)argc;
    (void)argv;
    JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &u);
    return JS_NewInt64(ctx, u.malloc_size);
}

static JSValue js_failat(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t k;
    (void)this_val;
    (void)argc;
    if (JS_ToInt64(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    oomrt_fail_at = (long)k;
    return JS_UNDEFINED;
}

static void global_fn(JSContext* ctx, JSValueConst g, const char* name, JSCFunction* f, int len)
{
    JS_SetPropertyStr(ctx, g, name, JS_NewCFunction(ctx, f, name, len));
}

static JSContext* new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    JSValue g;
    if (!ctx)
        return NULL;
    js_nat_init_all(ctx);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    global_fn(ctx, g, "run", js_run, 1);
    global_fn(ctx, g, "awaitOnly", js_await_only, 1);
    global_fn(ctx, g, "callThenAwait", js_call_then_await, 2);
    global_fn(ctx, g, "bounce", js_bounce, 3);
    global_fn(ctx, g, "runAt", js_run_at, 2);
    global_fn(ctx, g, "aw", js_aw, 1);
    global_fn(ctx, g, "off", js_off, 1);
    global_fn(ctx, g, "spin", js_spin, 1);
    global_fn(ctx, g, "gc", js_gc, 0);
    global_fn(ctx, g, "pending", js_pending, 0);
    global_fn(ctx, g, "rnd", js_rnd, 1);
    global_fn(ctx, g, "rounds", js_rounds, 0);
    global_fn(ctx, g, "report", js_report, 2);
    global_fn(ctx, g, "tally", js_tally, 5);
    global_fn(ctx, g, "done", js_done, 0);
    global_fn(ctx, g, "arm", js_arm, 0);
    global_fn(ctx, g, "usage", js_usage, 0);
    global_fn(ctx, g, "failat", js_failat, 1);
    JS_SetPropertyStr(ctx, g, "tailcall", JS_NewBool(ctx, TAILCALL));
    JS_FreeValue(ctx, g);
    return ctx;
}

static void* live_malloc(JSMallocState* s, size_t n)
{
    void* p = oomrt_malloc(s, n);
    live_blocks += p != NULL;
    return p;
}

static void live_free(JSMallocState* s, void* p)
{
    live_blocks -= p != NULL;
    oomrt_free(s, p);
}

static void* live_realloc(JSMallocState* s, void* p, size_t n)
{
    void* q = oomrt_realloc(s, p, n);
    if (!p)
        live_blocks += q != NULL;
    else if (!n)
        live_blocks--;
    return q;
}

static const JSMallocFunctions live_mf = { live_malloc, live_free, live_realloc, oomrt_usable };

static JSRuntime* new_rt(void)
{
    JSRuntime* rt;
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    rt = JS_NewRuntime2(&live_mf, NULL);
    unsetenv("DYNAJS_MALLOC_POOLS");
    if (!rt)
        return NULL;
    js_std_init_handlers(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    JS_SetInterruptHandler(rt, handler, NULL);
    JS_SetMaxStackSize(rt, 6 << 20);
    return rt;
}

static void check(int ok, const char* what, long at)
{
    checks++;
    if (!ok) {
        fails++;
        printf("FAIL: %s (%ld)\n", what, at);
    }
}

static void free_rt(JSRuntime* rt, JSContext* ctx)
{
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    check(live_blocks == 0, "every block is freed with the runtime", live_blocks);
    live_blocks = 0;
}

static void dump(JSContext* ctx, const char* what)
{
    JSValue e = JS_GetException(ctx);
    const char* s = JS_ToCString(ctx, e);
    if (!s) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        printf("FAIL: %s\n", what);
    } else {
        printf("FAIL: %s: %s\n", what, s);
        JS_FreeCString(ctx, s);
    }
    fails++;
    JS_FreeValue(ctx, e);
}

static int eval(JSContext* ctx, const char* src, size_t n, const char* name, int flags)
{
    JSValue v = JS_Eval(ctx, src, n, name, flags);
    int bad = JS_IsException(v);
    JS_FreeValue(ctx, v);
    return bad ? -1 : 0;
}

static void run_lines(JSContext* ctx, const char* const* lines, size_t count, const char* name)
{
    size_t i, n = 0, cap = 0;
    char* src;
    for (i = 0; i < count; i++)
        cap += strlen(lines[i]);
    src = malloc(cap + 1);
    if (!src) {
        check(0, "no memory for the case script", 0);
        return;
    }
    for (i = 0; i < count; i++) {
        memcpy(src + n, lines[i], strlen(lines[i]));
        n += strlen(lines[i]);
    }
    src[n] = 0;
    done = 0;
    if (eval(ctx, src, n, name, JS_EVAL_TYPE_MODULE))
        dump(ctx, "module");
    free(src);
    if (js_std_loop(ctx))
        dump(ctx, "loop");
    check(done == 1, "the case script finished", done);
}

static const char* const case_lines[] = {
    "const T = (c, m) => report(!!c, m);\n",
    "const section = async (name, fn) => { try { await fn(); } catch (e) { T(false, name + \" threw \" + e + \"\\n\" + (e && e.stack)); } };\n",
    "const gate = () => { let res, rej; const p = new Promise((a, b) => { res = a; rej = b; }); return { p, res, rej }; };\n",
    "const lim = (n) => tailcall ? n : Math.min(n, 200);\n",
    "const tick = () => new Promise((r) => setTimeout(r, 0));\n",
    "function junk(n, a, b, c, d, e) { const x = \"junk\" + n, y = { n }, z = [a, b, c]; return n ? junk(n - 1, x, y, z, 1, 2) + 0 : x.length + y.n + z.length + (d | 0) + (e | 0); }\n",
    "const churn = (n = 120) => { junk(n, 1, 2, 3, 4, 5); [1, 2, 3].map((v) => junk(8, v, v, v, v, v)); };\n",
    "const atDepth = (n, fn) => { if (!n) return fn(); const keep = { n }; const r = atDepth(n - 1, fn); if (keep.n !== n) throw new Error(\"host local clobbered\"); return r; };\n",
    "const launch = (fn, ...a) => { const pad = [1, 2, 3, 4]; const p = run(fn, ...a); return pad.length === 4 ? p : null; };\n",
    "const outcome = (p) => p.then((v) => [\"ok\", v], (e) => [\"err\", String(e && e.message)]);\n",
    "\n",
    "const shapes = {\n",
    "    getter: (w) => ({ get k() { const a = \"a\", b = { x: 7 }; w(); return a + b.x; } }).k,\n",
    "    setter: (w) => { let got; const o = { set k(v) { const a = [v, 2]; w(); got = a[0] + a[1]; } }; o.k = 5; return got; },\n",
    "    valueOf: (w) => +{ valueOf() { const a = 1, b = 2; w(); return a + b; } },\n",
    "    toString: (w) => `${{ toString() { const s = \"s\", t = \"t\"; w(); return s + t; } }}`,\n",
    "    toPrimitive: (w) => `${{ [Symbol.toPrimitive](h) { const s = h + \"!\"; w(); return s; } }}`,\n",
    "    proxy: (w) => {\n",
    "        const p = new Proxy({ a: 1 }, {\n",
    "            get(t, k) { const q = \"g\" + String(k); w(); return q; },\n",
    "            has(t, k) { const q = k.length; w(); return q > 0; },\n",
    "            ownKeys(t) { const q = [\"z\"]; w(); return q; },\n",
    "            getOwnPropertyDescriptor() { const d = { value: 1, enumerable: true, configurable: true }; w(); return d; },\n",
    "        });\n",
    "        return p.foo + (\"x\" in p) + Object.keys(p).join();\n",
    "    },\n",
    "    map: (w) => { const base = 10; return [1, 2, 3].map((v, i) => { const s = base + v; if (i === 1) w(); return s * 2; }).join(); },\n",
    "    filter: (w) => [1, 2, 3, 4].filter((v) => { const s = v % 2; if (v === 3) w(); return s === 1; }).join(),\n",
    "    reduce: (w) => [1, 2, 3, 4].reduce((a, v) => { const s = a * 10 + v; if (v === 2) w(); return s; }, 0),\n",
    "    forEach: (w) => { let acc = \"\"; [1, 2, 3].forEach((v) => { const s = \"<\" + v; w(); acc += s; }); return acc; },\n",
    "    some: (w) => [1, 2, 3].some((v) => { if (v === 2) w(); return v === 3; }),\n",
    "    every: (w) => [1, 2, 3].every((v) => { if (v === 2) w(); return v > 0; }),\n",
    "    find: (w) => [1, 2, 3].find((v) => { const s = v * v; if (v === 2) w(); return s === 9; }),\n",
    "    findIndex: (w) => [1, 2, 3].findIndex((v) => { if (v === 1) w(); return v === 2; }),\n",
    "    findLast: (w) => [1, 2, 3].findLast((v) => { const s = v + 1; if (v === 2) w(); return s === 2; }),\n",
    "    flatMap: (w) => [1, 2].flatMap((v) => { const s = [v, v]; w(); return s; }).join(),\n",
    "    typedMap: (w) => new Int32Array([1, 2, 3]).map((v) => { const s = v * 3; if (v === 2) w(); return s; }).join(),\n",
    "    typedFilter: (w) => new Uint8Array([1, 2, 3]).filter((v) => { const s = v > 1; if (v === 2) w(); return s; }).join(),\n",
    "    sort: (w) => { let once = false; return [3, 1, 2, 5, 4].sort((a, b) => { const d = a - b; if (!once) { once = true; w(); } return d; }).join(); },\n",
    "    iterForEach: (w) => { let acc = \"\"; [1, 2, 3].values().forEach((v) => { const s = \"i\" + v; w(); acc += s; }); return acc; },\n",
    "    iterReduce: (w) => [1, 2, 3].values().map((v) => { const s = v * 2; if (v === 2) w(); return s; }).reduce((a, v) => { const t = a + v; w(); return t; }, 0),\n",
    "    iterSome: (w) => [1, 2, 3].values().filter((v) => { const s = v > 0; w(); return s; }).some((v) => v === 3),\n",
    "    iterToArray: (w) => [1, 2].values().map((v) => { const s = v + \"m\"; w(); return s; }).flatMap((v) => { const t = [v, v]; w(); return t; }).toArray().join(),\n",
    "    forOf: (w) => {\n",
    "        const it = { [Symbol.iterator]() { let i = 0; return { next() { const k = ++i; w(); return { done: k > 3, value: k }; } }; } };\n",
    "        let acc = 0; for (const v of it) acc = acc * 10 + v; return acc;\n",
    "    },\n",
    "    destructure: (w) => { const [a, b] = { *[Symbol.iterator]() { const q = 4; w(); yield q; yield q + 1; } }; return a * 10 + b; },\n",
    "    generator: (w) => { function* g() { const a = \"ga\", b = { n: 2 }; w(); yield a + b.n; w(); yield b.n; } const it = g(); return it.next().value + it.next().value; },\n",
    "    asyncFn: (w) => { let seen = \"\"; (async function () { const a = \"as\"; w(); seen = a + \"ync\"; })(); return seen; },\n",
    "    ctor: (w) => { function F(x) { const a = x + 1; w(); this.v = a; } return new F(4).v; },\n",
    "    derived: (w) => { class A { constructor() { const a = 1; w(); this.a = a; } } class B extends A { constructor() { const b = 2; super(); w(); this.b = b; } } const o = new B(); return o.a * 10 + o.b; },\n",
    "    ctorPrimitive: (w) => { function F() { const a = 3; this.v = a; w(); return a; } return new F().v; },\n",
    "    tail: (w) => { const c = (n, acc) => { if (n === 0) { w(); return acc; } return c(n - 1, acc + n); }; return c(20, 0); },\n",
    "    tailWide: (w) => { const wide = (a, b, c, d, e, f, g, h) => { const s = [a, b, c, d, e, f, g, h]; w(); return s.join(\"\"); }; const hop = (x) => { return wide(x, 2, 3, 4, 5, 6, 7, 8); }; return hop(1); },\n",
    "    spread: (w) => { const f = (...a) => { const n = a.length; w(); return n + a[n - 1]; }; return f(...Array.from({ length: 300 }, (_, i) => i)); },\n",
    "    applyHuge: (w) => { function f() { const n = arguments.length; w(); return n + arguments[n - 1]; } return f.apply(null, new Array(20000).fill(5)); },\n",
    "    bound: (w) => { function f(a, b) { const s = this.t + a + b; w(); return s; } return f.bind({ t: \"t\" }, 1)(2); },\n",
    "    evalIn: (w) => { const a = 5; return eval(\"const b = 6; w(); a * b\"); },\n",
    "    finallyThrow: (w) => { let log = \"\"; try { try { const a = \"x\"; w(); throw new Error(a); } finally { w(); log += \"f\"; } } catch (e) { log += e.message; } return log; },\n",
    "    replace: (w) => \"aXbXc\".replace(/X/g, (m, off) => { const s = off + \"\"; w(); return s; }),\n",
    "    toJSON: (w) => JSON.stringify({ k: { toJSON() { const a = \"j\"; w(); return a; } } }),\n",
    "    reviver: (w) => JSON.parse(\"[1,2]\", (k, v) => { const s = v; if (k === \"0\") w(); return s; }).join(),\n",
    "    executor: (w) => { let seen; new Promise(() => { const a = \"ex\"; w(); seen = a; }); return seen; },\n",
    "    hasInstance: (w) => ({}) instanceof { [Symbol.hasInstance]() { const a = true; w(); return a; } },\n",
    "    template: (w) => ((s, v) => { const a = s[0] + v; w(); return a; })`q${1}`,\n",
    "    arrayFrom: (w) => Array.from({ length: 3 }, (_, i) => { const s = i * 7; if (i === 1) w(); return s; }).join(),\n",
    "    mapForEach: (w) => { let acc = 0; new Map([[1, 2], [3, 4]]).forEach((v, k) => { const s = v * k; w(); acc += s; }); return acc; },\n",
    "};\n",
    "\n",
    "const expected = {};\n",
    "for (const [name, s] of Object.entries(shapes)) expected[name] = JSON.stringify(s(() => {}));\n",
    "\n",
    "await section(\"every shape survives a suspension while the launcher returns\", async () => {\n",
    "    for (const kind of [\"gate\", \"pool\", \"thread\"]) {\n",
    "        for (const [name, s] of Object.entries(shapes)) {\n",
    "            const gates = [];\n",
    "            const w = kind === \"gate\" ? () => { const g = gate(); gates.push(g); aw(g.p); } : () => off(kind === \"pool\" ? 1 : 0);\n",
    "            const p = launch(() => JSON.stringify(s(w)));\n",
    "            let done = false, res;\n",
    "            outcome(p).then((r) => { done = true; res = r; });\n",
    "            churn();\n",
    "            while (!done) {\n",
    "                if (gates.length) gates.shift().res();\n",
    "                churn(60);\n",
    "                await tick();\n",
    "            }\n",
    "            T(res[0] === \"ok\" && res[1] === expected[name], kind + \" \" + name + \": \" + res + \" want \" + expected[name]);\n",
    "        }\n",
    "    }\n",
    "});\n",
    "\n",
    "await section(\"all shapes suspended at once resume in any order\", async () => {\n",
    "    for (const order of [\"fifo\", \"lifo\", \"random\"]) {\n",
    "        const gates = [], ps = [];\n",
    "        for (const [name, s] of Object.entries(shapes))\n",
    "            ps.push(outcome(launch(() => JSON.stringify(s(() => { const g = gate(); gates.push(g); aw(g.p); })))).then((r) => [name, r]));\n",
    "        let left = ps.length;\n",
    "        for (const p of ps) p.then(() => left--);\n",
    "        while (left) {\n",
    "            if (gates.length) {\n",
    "                const i = order === \"fifo\" ? 0 : order === \"lifo\" ? gates.length - 1 : rnd(gates.length);\n",
    "                gates.splice(i, 1)[0].res();\n",
    "            }\n",
    "            churn(30);\n",
    "            await tick();\n",
    "        }\n",
    "        for (const [name, r] of await Promise.all(ps))\n",
    "            T(r[0] === \"ok\" && r[1] === expected[name], order + \" \" + name + \": \" + r);\n",
    "    }\n",
    "});\n",
    "\n",
    "await section(\"captured variables of suspended frames stay readable and writable\", async () => {\n",
    "    const box = {}, g = gate();\n",
    "    const sloppy = new Function(\"box\", \"w\", \"a\", \"b\", \"box.args = arguments; w(); return a + ':' + b + ':' + arguments.length;\");\n",
    "    const p = launch(() => {\n",
    "        let x = 1;\n",
    "        const y = \"yy\";\n",
    "        box.set = (v) => { x = v; };\n",
    "        box.get = () => x + y;\n",
    "        const r = sloppy(box, () => aw(g.p), \"A\", \"B\");\n",
    "        return r + \":\" + x;\n",
    "    });\n",
    "    churn();\n",
    "    T(box.get() === \"1yy\", \"host reads a captured local of a suspended frame: \" + box.get());\n",
    "    box.set(42);\n",
    "    T(box.args[2] === \"A\", \"host reads mapped arguments: \" + box.args[2]);\n",
    "    box.args[2] = \"Z\";\n",
    "    churn();\n",
    "    gc();\n",
    "    g.res();\n",
    "    const r = await p;\n",
    "    T(r === \"Z:B:4:42\", \"resumed frames see the host writes: \" + r);\n",
    "    T(box.get() === \"42yy\", \"closed over variable survives the frame: \" + box.get());\n",
    "});\n",
    "\n",
    "await section(\"throw after resume rejects with the fiber's own stack\", async () => {\n",
    "    const g = gate();\n",
    "    const inner = () => { const a = \"deep\"; aw(g.p); throw new Error(a); };\n",
    "    const mid = () => [1].map(() => inner());\n",
    "    const p = launch(function fiberRoot() { return mid(); });\n",
    "    churn();\n",
    "    g.res();\n",
    "    try {\n",
    "        await p;\n",
    "        T(false, \"must reject\");\n",
    "    } catch (e) {\n",
    "        T(e.message === \"deep\", \"message \" + e.message);\n",
    "        T(/inner/.test(e.stack) && /fiberRoot/.test(e.stack) && !/junk|launch/.test(e.stack), \"stack \" + e.stack);\n",
    "    }\n",
    "    const g2 = gate();\n",
    "    const p2 = launch(() => ({ get k() { aw(g2.p); return 1; } }).k);\n",
    "    g2.rej(new Error(\"gate rejected\"));\n",
    "    T((await outcome(p2))[1] === \"gate rejected\", \"rejection reaches the suspended frame\");\n",
    "});\n",
    "\n",
    "await section(\"GC while frames with cycles are suspended\", async () => {\n",
    "    const gates = [], ps = [];\n",
    "    for (let i = 0; i < 20; i++) {\n",
    "        const g = gate();\n",
    "        gates.push(g);\n",
    "        ps.push(launch((n) => {\n",
    "            const a = { n }, b = { a }; a.b = b;\n",
    "            const f = () => a.b.a.n;\n",
    "            aw(g.p);\n",
    "            return f() === n && b.a === a;\n",
    "        }, i));\n",
    "    }\n",
    "    for (let i = 0; i < 3; i++) { gc(); churn(); }\n",
    "    gates.forEach((g) => g.res());\n",
    "    const r = await Promise.all(ps);\n",
    "    T(r.every((v) => v === true), \"values survive GC: \" + r);\n",
    "});\n",
    "\n",
    "await section(\"fiber started from a fiber's JS frame, resumed in both orders\", async () => {\n",
    "    for (const outerFirst of [true, false]) {\n",
    "        const go = gate(), gi = gate(), box = {};\n",
    "        const p = launch(() => {\n",
    "            const a = \"outer\", keep = { a };\n",
    "            box.inner = run(() => { const b = \"inner\"; aw(gi.p); return b + \"-done\"; });\n",
    "            aw(go.p);\n",
    "            return keep.a + \"-done\";\n",
    "        });\n",
    "        churn();\n",
    "        (outerFirst ? go : gi).res();\n",
    "        churn();\n",
    "        await tick();\n",
    "        (outerFirst ? gi : go).res();\n",
    "        churn();\n",
    "        T((await p) === \"outer-done\", \"outer, outerFirst=\" + outerFirst);\n",
    "        T((await box.inner) === \"inner-done\", \"inner, outerFirst=\" + outerFirst);\n",
    "    }\n",
    "    const g = gate();\n",
    "    const p = launch(() => { const s = \"parent\"; const r = aw(run(() => { const t = \"child\"; aw(g.p); return t; })); return s + \"+\" + r; });\n",
    "    churn();\n",
    "    g.res();\n",
    "    T((await p) === \"parent+child\", \"parent suspended on its child\");\n",
    "});\n",
    "\n",
    "await section(\"resume from a host frame deeper than the launcher\", async () => {\n",
    "    const gates = [], ps = [];\n",
    "    for (let i = 0; i < 8; i++) {\n",
    "        const g = gate();\n",
    "        gates.push(g);\n",
    "        ps.push(launch((n) => atDepth(n * 3, () => { const s = \"d\" + n; aw(g.p); return s; }), i));\n",
    "    }\n",
    "    for (let i = 0; i < 8; i++) {\n",
    "        atDepth(150 + i * 40, () => { const mine = { i }; gates[7 - i].res(); spin(tick()); if (mine.i !== i) throw new Error(\"clobbered\"); });\n",
    "        churn();\n",
    "    }\n",
    "    const r = await Promise.all(ps);\n",
    "    T(r.join() === \"d0,d1,d2,d3,d4,d5,d6,d7\", \"deep resume: \" + r);\n",
    "});\n",
    "\n",
    "const rec = (n, f) => { if (!n) return f(); const k = \"r\" + n; const v = rec(n - 1, f); if (k !== \"r\" + n) throw new Error(\"clobbered at \" + n); return v; };\n",
    "\n",
    "await section(\"recursion across chunk sizes, suspend and resume at oscillating depth\", async () => {\n",
    "    const gates = [];\n",
    "    const w = () => { const g = gate(); gates.push(g); aw(g.p); };\n",
    "    const depths = [1, 3, 5, 9, 17, 40, 2, 200, 3, 700, 1, 1500, 4, 2000, 6].map(lim);\n",
    "    const ps = [0, 1, 2].map(() => launch(() => depths.map((d) => rec(d, () => { w(); return d; })).join()));\n",
    "    let left = ps.length;\n",
    "    for (const p of ps) p.then(() => left--, () => left--);\n",
    "    while (left) {\n",
    "        if (gates.length) gates.splice(rnd(gates.length), 1)[0].res();\n",
    "        churn(rnd(200));\n",
    "        await tick();\n",
    "    }\n",
    "    for (const r of await Promise.all(ps)) T(r === depths.join(), \"oscillating depth: \" + r);\n",
    "    const g = gate();\n",
    "    const p = launch(() => rec(lim(5000), () => { aw(g.p); return \"bottom\"; }));\n",
    "    churn();\n",
    "    g.res();\n",
    "    T((await p) === \"bottom\", \"deep suspension\");\n",
    "});\n",
    "\n",
    "await section(\"generator and iterator helper re-entry while a fiber is suspended inside\", async () => {\n",
    "    const g = gate();\n",
    "    function* gen() { const a = \"in\"; aw(g.p); yield a; }\n",
    "    const it = gen();\n",
    "    const p = launch(() => it.next().value);\n",
    "    churn();\n",
    "    let msg = \"\";\n",
    "    try { it.next(); } catch (e) { msg = String(e); }\n",
    "    T(/TypeError/.test(msg), \"running generator refused: \" + msg);\n",
    "    g.res();\n",
    "    T((await p) === \"in\", \"generator value\");\n",
    "});\n",
    "\n",
    "for (const [kind, make, first] of [\n",
    "    [\"map\", (src, fn) => src.map(fn), \"1m\"],\n",
    "    [\"filter\", (src, fn) => src.filter((v) => fn(v) !== \"\"), \"1\"],\n",
    "    [\"flatMap\", (src, fn) => src.flatMap((v) => [fn(v)]), \"1m\"],\n",
    "    [\"map.take.filter\", (src, fn) => src.map(fn).take(9).filter((v) => !!v), \"1m\"],\n",
    "]) {\n",
    "    await section(\"a fiber never runs the \" + kind + \" helper in its starter's prepared frame\", async () => {\n",
    "        const g = gate();\n",
    "        let suspend = false, helper, p, thrown = \"\";\n",
    "        const seen = [];\n",
    "        helper = make([1, 2, 3, 4].values(), (v) => {\n",
    "            const a = \"alpha\" + v, b = { v };\n",
    "            if (suspend) { suspend = false; aw(g.p); seen.push(a + \":\" + b.v); }\n",
    "            return v + \"m\";\n",
    "        });\n",
    "        const start = () => {\n",
    "            try {\n",
    "                helper.forEach(function cb(v) {\n",
    "                    if (String(v) === first && !p)\n",
    "                        p = run(() => ({ get k() { suspend = true; const r = helper.next(); return \"got \" + r.value; } }).k);\n",
    "                });\n",
    "            } catch (e) { thrown = e.constructor.name; }\n",
    "        };\n",
    "        start();\n",
    "        churn();\n",
    "        T(thrown === \"TypeError\", \"the running helper is refused: \" + thrown);\n",
    "        churn();\n",
    "        g.res();\n",
    "        const r = await p;\n",
    "        T(r === (kind === \"filter\" ? \"got 2\" : \"got 2m\"), \"fiber value \" + r);\n",
    "        T(seen.join() === \"alpha2:2\", \"helper frame locals \" + seen);\n",
    "    });\n",
    "    await section(\"a fiber whose entry is the \" + kind + \" helper's next never enters the prepared frame\", async () => {\n",
    "        const g = gate();\n",
    "        let suspend = false, helper, p, thrown = \"\";\n",
    "        const seen = [];\n",
    "        helper = make([1, 2, 3, 4].values(), (v) => {\n",
    "            const a = \"alpha\" + v, b = { v };\n",
    "            if (suspend) { suspend = false; aw(g.p); seen.push(a + \":\" + b.v); }\n",
    "            return v + \"m\";\n",
    "        });\n",
    "        const bound = helper.next.bind(helper);\n",
    "        try {\n",
    "            helper.forEach((v) => { if (String(v) === first && !p) { suspend = true; p = run(bound); } });\n",
    "        } catch (e) { thrown = e.constructor.name; }\n",
    "        churn();\n",
    "        T(thrown === \"TypeError\", \"the running helper is refused: \" + thrown);\n",
    "        g.res();\n",
    "        const r = await p;\n",
    "        T(String(r.value) === (kind === \"filter\" ? \"2\" : \"2m\"), \"fiber value \" + r.value);\n",
    "        T(seen.join() === \"alpha2:2\", \"helper frame locals \" + seen);\n",
    "    });\n",
    "    await section(\"the \" + kind + \" helper prepared inside a fiber is usable from the host\", async () => {\n",
    "        const g = gate();\n",
    "        const helper = make([1, 2, 3, 4, 5].values(), (v) => { const a = v + \"m\"; return a; });\n",
    "        const got = [], host = [];\n",
    "        const p = launch(() => {\n",
    "            helper.forEach((v) => { got.push(String(v)); if (got.length === 2) aw(g.p); });\n",
    "            return got.join();\n",
    "        });\n",
    "        churn();\n",
    "        atDepth(30, () => host.push(String(helper.next().value)));\n",
    "        churn();\n",
    "        g.res();\n",
    "        const r = await p;\n",
    "        const all = [...got, ...host].sort().join();\n",
    "        T(all === (kind === \"filter\" ? \"1,2,3,4,5\" : \"1m,2m,3m,4m,5m\"), \"every element consumed once: \" + all + \" / \" + r);\n",
    "    });\n",
    "}\n",
    "\n",
    "const mix = (a, l) => (a * 31 + l + 7) % 1000003;\n",
    "const model = (spec, seed) => {\n",
    "    const acc = [seed];\n",
    "    for (let l = 0; l < spec.d; l++) acc.push(mix(acc[l], l));\n",
    "    let r = 0;\n",
    "    for (let l = spec.d - 1; l >= 0; l--) r = (r + acc[l + 1] + l) % 1000003;\n",
    "    return r;\n",
    "};\n",
    "function Level(spec, l, a, env) { this.r = level(spec, l, a, env); }\n",
    "function* genLevel(spec, l, a, env) { yield level(spec, l, a, env); }\n",
    "function tailLevel(spec, l, a, env) { return level(spec, l, a, env); }\n",
    "function wideLevel(spec, l, a, env) {\n",
    "    const q0 = a, q1 = l, q2 = a + l, q3 = \"w\" + a, q4 = [a], q5 = { l }, q6 = a, q7 = l, q8 = a, q9 = l;\n",
    "    const r0 = a, r1 = l, r2 = a + l, r3 = \"w\" + a, r4 = [a], r5 = { l }, r6 = a, r7 = l, r8 = a, r9 = l;\n",
    "    const keep = () => q0 + q1 + q2 + q4[0] + q5.l + q6 + q7 + q8 + q9 + r0 + r1 + r2 + r4[0] + r5.l + r6 + r7 + r8 + r9;\n",
    "    const want = keep();\n",
    "    const v = level(spec, l, a, env);\n",
    "    if (keep() !== want || q3 !== r3 || q3 !== \"w\" + a) throw new Error(\"wide locals clobbered at \" + l);\n",
    "    return v;\n",
    "}\n",
    "function level(spec, l, a, env) {\n",
    "    if (l === spec.d) return 0;\n",
    "    const b = mix(a, l), c = \"v\" + b, d = { b, l }, e = () => d.b + d.l;\n",
    "    const st = spec.steps[l];\n",
    "    if (st.before) env.wait(st.before);\n",
    "    let r;\n",
    "    switch (st.how) {\n",
    "    case 0: r = level(spec, l + 1, b, env); break;\n",
    "    case 1: r = ({ get k() { return level(spec, l + 1, b, env); } }).k; break;\n",
    "    case 2: r = +{ valueOf() { return level(spec, l + 1, b, env); } }; break;\n",
    "    case 3: r = [0].map(() => level(spec, l + 1, b, env))[0]; break;\n",
    "    case 4: r = new Level(spec, l + 1, b, env).r; break;\n",
    "    case 5: r = tailLevel(spec, l + 1, b, env); break;\n",
    "    case 6: r = level.apply(null, [spec, l + 1, b, env, ...new Array(st.extra).fill(l)]); break;\n",
    "    case 7: r = [1].values().map(() => level(spec, l + 1, b, env)).reduce((x, y) => x + y, 0); break;\n",
    "    case 8: r = genLevel(spec, l + 1, b, env).next().value; break;\n",
    "    case 9: r = aw(run(() => level(spec, l + 1, b, env))); break;\n",
    "    case 10: r = wideLevel(spec, l + 1, b, env); break;\n",
    "    case 11: [1].values().forEach(() => { r = level(spec, l + 1, b, env); }); break;\n",
    "    default: r = [0, 1].find((i) => { r = level(spec, l + 1, b, env); return true; }) === 0 ? r : -1; break;\n",
    "    }\n",
    "    if (st.after) env.wait(st.after);\n",
    "    if (spec.throwAt === l) throw new Error(\"t\" + l);\n",
    "    if (c !== \"v\" + b || e() !== b + l) throw new Error(\"locals clobbered at \" + l);\n",
    "    return (r + b + l) % 1000003;\n",
    "}\n",
    "const mkspec = () => {\n",
    "    const d = rnd(10) ? 1 + rnd(14) : 20 + rnd(60);\n",
    "    const steps = [];\n",
    "    for (let l = 0; l < d; l++) {\n",
    "        let how = rnd(13);\n",
    "        if (how === 9 && rnd(3)) how = 0;\n",
    "        steps.push({\n",
    "            how, extra: how === 6 ? (rnd(40) ? rnd(200) : 17000 + rnd(2000)) : 0,\n",
    "            before: rnd(6) ? 0 : 1 + (rnd(4) ? 0 : 1 + rnd(2)),\n",
    "            after: rnd(8) ? 0 : 1 + (rnd(4) ? 0 : 1 + rnd(2)),\n",
    "        });\n",
    "    }\n",
    "    return { d, steps, throwAt: rnd(8) ? -1 : rnd(d) };\n",
    "};\n",
    "\n",
    "await section(\"seeded model of suspend and resume orders\", async () => {\n",
    "    const R = rounds();\n",
    "    let fibers = 0, suspensions = 0, bad = 0;\n",
    "    for (let it = 0; it < R && !bad; it++) {\n",
    "        const pending = [], jobs = [];\n",
    "        let left = 0;\n",
    "        const env = { wait: (k) => { suspensions++; if (k === 1) { const g = gate(); pending.push(g); aw(g.p); } else off(k === 2 ? 1 : 0); } };\n",
    "        const add = () => {\n",
    "            const spec = mkspec(), seed = rnd(1000), j = { spec, seed };\n",
    "            left++;\n",
    "            fibers++;\n",
    "            j.p = outcome(atDepth(rnd(40), () => launch(() => level(spec, 0, seed, env)))).then((r) => { left--; j.r = r; });\n",
    "            jobs.push(j);\n",
    "        };\n",
    "        for (let i = 1 + rnd(8); i > 0; i--) add();\n",
    "        let turns = 0;\n",
    "        while (left && turns++ < 20000) {\n",
    "            if (pending.length) {\n",
    "                const g = pending.splice(rnd(pending.length), 1)[0];\n",
    "                if (!rnd(5)) atDepth(rnd(80), () => { g.res(); spin(tick()); });\n",
    "                else g.res();\n",
    "            }\n",
    "            churn(rnd(100));\n",
    "            if (!rnd(9)) gc();\n",
    "            if (jobs.length < 20 && !rnd(6)) add();\n",
    "            await tick();\n",
    "        }\n",
    "        for (const j of jobs) {\n",
    "            const want = j.spec.throwAt >= 0 ? \"err,t\" + j.spec.throwAt : \"ok,\" + model(j.spec, j.seed);\n",
    "            if (String(j.r) !== want) { bad++; T(false, \"model round \" + it + \": got \" + j.r + \" want \" + want + \" spec \" + JSON.stringify(j.spec).slice(0, 600)); break; }\n",
    "        }\n",
    "    }\n",
    "    T(!bad && fibers >= R && suspensions >= R, \"model ran \" + fibers + \" fibers, \" + suspensions + \" suspensions\");\n",
    "});\n",
    "\n",
    "const one = () => 1;\n",
    "const inFrame = (p) => aw(p);\n",
    "const deepRet = () => rec(300, one);\n",
    "const deepThenFrame = (p) => { rec(300, one); return aw(p); };\n",
    "const perFiber = async (n, start) => {\n",
    "    const gates = [], ps = new Array(n);\n",
    "    for (let i = 0; i < n; i++) gates.push(gate());\n",
    "    gc();\n",
    "    const before = usage();\n",
    "    for (let i = 0; i < n; i++) ps[i] = start(gates[i].p);\n",
    "    gc();\n",
    "    const held = usage() - before;\n",
    "    for (const g of gates) g.res(1);\n",
    "    await Promise.all(ps);\n",
    "    return held / n;\n",
    "};\n",
    "\n",
    "await section(\"bytes per suspended fiber\", async () => {\n",
    "    await perFiber(256, (p) => run(inFrame, p));\n",
    "    const plain = await perFiber(256, (p) => awaitOnly(p));\n",
    "    const called = await perFiber(256, (p) => callThenAwait(one, p));\n",
    "    const deepCalled = await perFiber(256, (p) => callThenAwait(deepRet, p));\n",
    "    const frames = await perFiber(256, (p) => run(inFrame, p));\n",
    "    const deepFrames = await perFiber(256, (p) => run(deepThenFrame, p));\n",
    "    T(Math.abs(called - plain) < 200, \"a fiber suspended with no JS frame keeps no value stack: \" + called + \" vs \" + plain);\n",
    "    T(Math.abs(deepCalled - plain) < 200, \"nor after deep recursion: \" + deepCalled + \" vs \" + plain);\n",
    "    T(deepFrames - frames < 700, \"unused chunks are released at suspension: \" + deepFrames + \" vs \" + frames);\n",
    "    T(frames - plain > 100 || !tailcall, \"a suspended frame has its own storage: \" + (frames - plain));\n",
    "    T(frames - plain < 3000, \"the first chunk is small: \" + (frames - plain));\n",
    "    tally(plain, called, deepCalled, frames, deepFrames);\n",
    "});\n",
    "\n",
    "await section(\"repeated suspend rounds do not grow memory\", async () => {\n",
    "    const round = async () => {\n",
    "        await perFiber(128, (p) => run(inFrame, p));\n",
    "        await perFiber(128, (p) => run(deepThenFrame, p));\n",
    "        await perFiber(32, (p) => run(() => rec(600, () => aw(p))));\n",
    "        for (let i = 0; i < 4; i++) await tick();\n",
    "        gc();\n",
    "        return usage();\n",
    "    };\n",
    "    await round();\n",
    "    const a = await round();\n",
    "    let b;\n",
    "    for (let i = 0; i < 5; i++) b = await round();\n",
    "    T(b - a < 32768, \"plateau: \" + a + \" -> \" + b);\n",
    "});\n",
    "\n",
    "await section(\"a fiber that bounces between thread and JS keeps its callbacks intact\", async () => {\n",
    "    const f = (i) => { const k = \"b\" + i; return rec(i % 30, () => k.length > 1 ? i : -1); };\n",
    "    for (const cls of [0, 1, 2]) {\n",
    "        const n = cls === 0 ? 40 : 300;\n",
    "        const p = bounce(f, n, cls);\n",
    "        churn();\n",
    "        T((await p) === n * (n - 1) / 2, \"bounce class \" + cls);\n",
    "    }\n",
    "});\n",
    "\n",
    "await section(\"many suspended fibers leave the host its stack\", async () => {\n",
    "    const gates = [], ps = [];\n",
    "    for (let i = 0; i < 2000; i++) {\n",
    "        const g = gate();\n",
    "        gates.push(g);\n",
    "        ps.push(run((v, p) => { const a = v, b = a + 1, c = b + 1, d = c + 1; aw(p); return d - a; }, i, g.p));\n",
    "    }\n",
    "    T(rec(lim(3000), () => 1) === 1, \"host recursion with 2000 suspended fibers\");\n",
    "    T((await run(() => rec(lim(3000), () => 2))) === 2, \"fiber recursion with 2000 suspended fibers\");\n",
    "    while (gates.length) gates.splice(rnd(gates.length), 1)[0].res();\n",
    "    T((await Promise.all(ps)).every((v) => v === 3), \"all resume\");\n",
    "});\n",
    "\n",
    "await section(\"recursion through nested fibers ends in a stack error\", async () => {\n",
    "    if (!tailcall) return;\n",
    "    let depth = 0, err = null;\n",
    "    const fat = (d) => {\n",
    "        const a0 = d, a1 = d, a2 = d, a3 = d, a4 = d, a5 = d, a6 = d, a7 = d, a8 = d, a9 = d;\n",
    "        const b0 = d, b1 = d, b2 = d, b3 = d, b4 = d, b5 = d, b6 = d, b7 = d, b8 = d, b9 = d;\n",
    "        const c0 = d, c1 = d, c2 = d, c3 = d, c4 = d, c5 = d, c6 = d, c7 = d, c8 = d, c9 = d;\n",
    "        const e0 = d, e1 = d, e2 = d, e3 = d, e4 = d, e5 = d, e6 = d, e7 = d, e8 = d, e9 = d;\n",
    "        const f0 = d, f1 = d, f2 = d, f3 = d, f4 = d, f5 = d, f6 = d, f7 = d, f8 = d, f9 = d;\n",
    "        const g0 = d, g1 = d, g2 = d, g3 = d, g4 = d, g5 = d, g6 = d, g7 = d, g8 = d, g9 = d;\n",
    "        depth = Math.max(depth, d);\n",
    "        if (d >= 12000) return;\n",
    "        run(fat, d + 1).catch((e) => { err = err || e; });\n",
    "        return a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + b0 + b1 + b2 + b3 + b4 + b5 + b6 + b7 + b8 + b9 + c0 + c1 + c2 + c3 + c4 + c5 + c6 + c7 + c8 + c9 +\n",
    "            e0 + e1 + e2 + e3 + e4 + e5 + e6 + e7 + e8 + e9 + f0 + f1 + f2 + f3 + f4 + f5 + f6 + f7 + f8 + f9 + g0 + g1 + g2 + g3 + g4 + g5 + g6 + g7 + g8 + g9;\n",
    "    };\n",
    "    await run(fat, 0).catch((e) => { err = err || e; });\n",
    "    for (let i = 0; i < 4; i++) await tick();\n",
    "    T(err && /stack/.test(err.message), \"stack error, got \" + (err && err.message) + \" at depth \" + depth);\n",
    "    T(depth > 100 && depth < 12000, \"bounded depth \" + depth);\n",
    "    T((await run(() => rec(2000, () => 3))) === 3 && rec(2000, () => 4) === 4, \"usable after the stack error\");\n",
    "});\n",
    "\n",
    "await section(\"a first value stack chunk made next to the C stack limit stays in bounds\", async () => {\n",
    "    const r = (n) => n ? r(n - 1) + 1 : 0;\n",
    "    const want = lim(1500);\n",
    "    const body = () => r(want) + 0;\n",
    "    let ok = 0, deep = 0, other = \"\";\n",
    "    const ps = [];\n",
    "    for (let k = 0; k < 4096; k += 8)\n",
    "        ps.push(runAt(k, body).then((v) => { if (v === want) ok++; }, (e) => { if (/stack/.test(e.message)) deep++; else other = e.message; }));\n",
    "    for (let k = 4096; k < (1 << 21); k *= 2)\n",
    "        ps.push(runAt(k, body).then((v) => { if (v === want) ok++; }, (e) => { if (/stack/.test(e.message)) deep++; else other = e.message; }));\n",
    "    await Promise.all(ps);\n",
    "    T(!other && ok + deep === ps.length && (deep > 500 || !tailcall) && ok > 0, \"ok \" + ok + \" stack \" + deep + \" other \" + other);\n",
    "});\n",
    "\n",
    "await section(\"a patched then() cannot reach a finished or re-awaiting fiber\", async () => {\n",
    "    const patched = (then) => { const g = gate(); g.p.then = then; return g; };\n",
    "    const native = Promise.prototype.then;\n",
    "    const saved = [];\n",
    "    let g = patched(function (a, b) { saved.push(a, b); return native.call(this, a, b); });\n",
    "    let p = launch(() => \"got \" + aw(g.p));\n",
    "    g.res(\"v1\");\n",
    "    T((await p) === \"got v1\", \"kept callbacks: first delivery\");\n",
    "    for (const f of saved) { f(\"late\"); f(\"later\"); }\n",
    "    gc();\n",
    "    T(true, \"kept callbacks are inert after the fiber ended\");\n",
    "\n",
    "    g = patched(function (a) { a(\"sync\"); throw new Error(\"then threw after delivering\"); });\n",
    "    const delivered = launch(() => \"got \" + aw(g.p));\n",
    "    const leftover = pending();\n",
    "    T((await delivered) === \"got sync\", \"synchronous delivery then throw\");\n",
    "    T(!leftover, \"the late throw leaves nothing pending\");\n",
    "\n",
    "    g = patched(function (a, b) { a(\"one\"); a(\"two\"); b(new Error(\"three\")); });\n",
    "    T((await launch(() => \"got \" + aw(g.p))) === \"got one\", \"only the first synchronous delivery counts\");\n",
    "\n",
    "    const kept = [];\n",
    "    g = patched(function (a) { kept.push(a); throw new Error(\"then threw\"); });\n",
    "    const g2 = gate();\n",
    "    p = launch(() => {\n",
    "        let first = \"\";\n",
    "        try { aw(g.p); } catch (e) { first = e.message; }\n",
    "        kept[0](\"stale\");\n",
    "        return first + \"|\" + aw(g2.p);\n",
    "    });\n",
    "    await tick();\n",
    "    kept[0](\"stale again\");\n",
    "    await tick();\n",
    "    g2.res(\"second\");\n",
    "    T((await p) === \"then threw|second\", \"a stale callback never feeds a later await\");\n",
    "    kept[0](\"after the end\");\n",
    "\n",
    "    const stale = [];\n",
    "    g = patched(function (a) { stale.push(a); a(\"quick\"); });\n",
    "    const g3 = gate();\n",
    "    p = launch(() => aw(g.p) + \"|\" + aw(g3.p));\n",
    "    stale[0](\"wrong\");\n",
    "    await tick();\n",
    "    g3.res(\"right\");\n",
    "    T((await p) === \"quick|right\", \"a consumed callback never feeds the next await\");\n",
    "\n",
    "    let calls = 0, words = \"\";\n",
    "    const only = () => {\n",
    "        const q = new Promise(() => {});\n",
    "        q.tag = { word: \"w\" };\n",
    "        q.next = function () { words += this.tag.word; churn(8); return { done: ++calls > 3, value: \"own\" }; };\n",
    "        q.then = Iterator.prototype.forEach;\n",
    "        return q;\n",
    "    };\n",
    "    const first = await outcome(launch(() => aw(only())));\n",
    "    T(first[0] === \"ok\" && first[1] === \"own\" && calls === 4 && words === \"wwww\", \"a native then() keeps its receiver after delivering: \" + first + \" \" + words);\n",
    "\n",
    "    const g4 = gate();\n",
    "    Object.defineProperty(g4.p, \"then\", { get() { throw new Error(\"then getter\"); } });\n",
    "    T((await outcome(launch(() => aw(g4.p))))[1] === \"then getter\", \"a throwing then getter rejects the await\");\n",
    "\n",
    "    const nested = [];\n",
    "    g = patched(function (a) { a(\"sync in nest\"); });\n",
    "    p = launch(() => { const t = \"x\"; const r = aw(g.p); const h = gate(); nested.push(h); return t + r + aw(h.p); });\n",
    "    await tick();\n",
    "    nested[0].res(\"!\");\n",
    "    T((await p) === \"xsync in nest!\", \"synchronous delivery followed by a new suspension\");\n",
    "});\n",
    "\n",
    "done();\n",
};

static const char suspended[] = "var gates = [], got = [], settled = 0;\n"
                                "var gate = () => { let res; const p = new Promise((a) => { res = a; }); gates.push(res); return p; };\n"
                                "var rec = (n, f) => { if (!n) return f(); const k = 'r' + n; const v = rec(n - 1, f); if (k !== 'r' + n) throw new Error('clobbered'); return v; };\n"
                                "var start = (i) => run(() => { const a = 'f' + i, keep = () => a; return rec(i % 5 ? i % 40 : 300, () => ({ get k() { aw(gate()); return keep(); } }).k); })\n"
                                "    .then((v) => { got.push(v === 'f' + i); settled++; }, () => { settled++; });\n"
                                "for (let i = 0; i < 60; i++) start(i);\n"
                                "run(() => { const s = 'outer'; run(() => { const t = 'inner'; aw(gate()); return t; }); [1].map(() => aw(gate())); return s; });\n"
                                "run(() => { [1, 2].values().forEach((v) => { aw(gate()); }); });\n";

static void interrupt_cases(void)
{
    static const char spin_src[] = "var hit = run(() => { const a = 'spinning'; return [1].map(() => { aw(gate()); arm(); for (;;) {} })[0] + a; });\n"
                                   "gates[gates.length - 1]();\n";
    static const char drain[] = "for (const g of gates) g(1);\n";
    static const char after[] = "run(() => rec(50, () => 'again')).then((v) => { report(v === 'again', 'a new fiber after the interrupt'); report(got.every(Boolean), 'no fiber saw foreign locals'); done(); });\n";
    JSRuntime* rt = new_rt();
    JSContext* ctx = rt ? new_ctx(rt) : NULL;
    int turns;
    if (!ctx) {
        check(0, "no runtime", 0);
        return;
    }
    check(!eval(ctx, suspended, sizeof suspended - 1, "<suspended>", 0), "suspended fibers", 0);
    js_std_loop(ctx);
    check(!eval(ctx, spin_src, sizeof spin_src - 1, "<spin>", 0), "spin", 0);
    check(js_std_loop(ctx) != 0, "the interrupt reaches the loop", armed);
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    armed = 0;
    done = 0;
    check(!eval(ctx, drain, sizeof drain - 1, "<drain>", 0), "drain", 0);
    for (turns = 0; turns < 200 && js_std_loop(ctx); turns++)
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
    check(turns < 200, "the loop drains after the interrupt", turns);
    check(!eval(ctx, after, sizeof after - 1, "<after>", 0), "after", 0);
    if (js_std_loop(ctx))
        dump(ctx, "loop after interrupt");
    check(done == 1, "usable after the interrupt", done);
    free_rt(rt, ctx);
}

static void late_interrupt_case(void)
{
    static const char src[] = "var after = 0, q = new Promise(() => {});\n"
                              "q.then = (a) => { a('x'); arm(); for (;;) {} };\n"
                              "run(() => aw(q));\n"
                              "after = 1;\n";
    static const char later[] = "report(after === 0, 'nothing runs past an interrupt raised in then() after it delivered'); done();\n";
    JSRuntime* rt = new_rt();
    JSContext* ctx = rt ? new_ctx(rt) : NULL;
    int unc;
    if (!ctx) {
        check(0, "no runtime", 0);
        return;
    }
    unc = eval(ctx, src, sizeof src - 1, "<late>", 0) && JS_HasUncatchableException(ctx);
    check(unc, "the interrupt raised after a delivery reaches the caller", armed);
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    done = 0;
    check(!eval(ctx, later, sizeof later - 1, "<later>", 0), "later", 0);
    check(done == 1, "usable after it", done);
    js_std_loop(ctx);
    free_rt(rt, ctx);
}

static void end_cases(void)
{
    static const char offloaded[] = "for (let i = 0; i < 40; i++) run((n) => { const a = 'o' + n; return rec(n % 30, () => { off(n % 3); off(1); return a; }); }, i);\n"
                                    "run(() => { const s = 1; off(0); return [s].map(() => aw(gate())); });\n";
    static const char interrupted[] = "run(() => { const a = 2; arm(); [a].map(() => { for (;;) {} }); });\n";
    int mode;
    for (mode = 0; mode < 6; mode++) {
        JSRuntime* rt = new_rt();
        JSContext* ctx = rt ? new_ctx(rt) : NULL;
        if (!ctx) {
            check(0, "no runtime", mode);
            return;
        }
        check(!eval(ctx, suspended, sizeof suspended - 1, "<suspended>", 0), "end: suspended", mode);
        if (mode & 1)
            check(!eval(ctx, offloaded, sizeof offloaded - 1, "<offloaded>", 0), "end: offloaded", mode);
        if (mode == 2 || mode == 3)
            js_std_loop(ctx);
        if (mode >= 4) {
            eval(ctx, interrupted, sizeof interrupted - 1, "<interrupted>", 0);
            if (JS_HasException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
            if (mode == 5)
                js_std_loop(ctx);
            if (JS_HasException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
        armed = 0;
        free_rt(rt, ctx);
        check(1, "teardown with suspended fibers", mode);
    }
}

static const char oom_prelude[] = "var wide = (a, b, c, d, e, f, g, h) => { const q = [a, b, c, d, e, f, g, h]; return q.length; };\n"
                                  "var gate = () => { let res; const p = new Promise((a) => { res = a; }); return { p, res }; };\n"
                                  "var tail = (n, g) => walk(n, g);\n"
                                  "var walk = (n, g) => {\n"
                                  "    const s = 's' + n;\n"
                                  "    if (n === 24) { aw(g.p); return 1; }\n"
                                  "    const r = n % 4 === 0 ? [1].map(() => walk(n + 1, g))[0] : n % 4 === 1 ? tail(n + 1, g) : n % 4 === 2 ? walk.apply(null, [n + 1, g, 1, 2, 3, 4, 5, 6, 7, 8]) : (wide(1, 2, 3, 4, 5, 6, 7, 8), walk(n + 1, g));\n"
                                  "    if (s !== 's' + n) report(false, 'clobbered at ' + n);\n"
                                  "    return r;\n"
                                  "};\n"
                                  "var once = (k) => {\n"
                                  "    const g = gate();\n"
                                  "    let state = 'pending';\n"
                                  "    failat(k);\n"
                                  "    try {\n"
                                  "        run(() => walk(0, g)).then((v) => { state = v === 1 ? 'ok' : 'wrong ' + v; }, () => { state = 'rejected'; });\n"
                                  "        run(() => { off(1); const h = [1, 2].values().map((x) => x); h.forEach(() => { off(1); }); });\n"
                                  "        g.res(1);\n"
                                  "    } catch (e) { state = 'threw'; }\n"
                                  "    setTimeout(() => { failat(0); report(state !== 'wrong' && !state.startsWith('wrong '), 'oom ' + k + ': ' + state); done(); }, 1);\n"
                                  "};\n"
                                "var settle = (k) => {\n"
                                "    const g = gate();\n"
                                "    let state = 'pending';\n"
                                "    const p = run(() => { failat(k); return aw(g.p); });\n"
                                "    failat(0);\n"
                                "    p.then((v) => { state = v === 1 ? 'ok' : 'wrong'; }, () => { state = 'rejected'; });\n"
                                "    g.res(1);\n"
                                "    setTimeout(() => { report(state === 'ok' || state === 'rejected', 'a refusal while subscribing ' + k + ' settles the await: ' + state); done(); }, 1);\n"
                                "};\n";

static void oom_cases(void)
{
    static const char sanity[] = "failat(0); const g = gate(); run(() => walk(0, g)).then((v) => { report(v === 1, 'sound after refusal'); done(); }); g.res(1);\n";
    long k, clean = 0, refusals = 0;
    for (k = 1; k <= 64; k++) {
        JSRuntime* rt = new_rt();
        JSContext* ctx = rt ? new_ctx(rt) : NULL;
        char src[48];
        if (!ctx) {
            check(0, "no runtime", k);
            return;
        }
        check(!eval(ctx, oom_prelude, sizeof oom_prelude - 1, "<oom prelude>", 0), "oom prelude", k);
        snprintf(src, sizeof src, "settle(%ld);\n", k);
        done = 0;
        check(!eval(ctx, src, strlen(src), "<settle>", 0), "settle", k);
        if (js_std_loop(ctx))
            dump(ctx, "settle loop");
        oomrt_fail_at = 0;
        check(done == 1, "the subscribe sweep finished", k);
        free_rt(rt, ctx);
    }
    for (k = 1; k < 4000 && clean < 3; k++) {
        JSRuntime* rt = new_rt();
        JSContext* ctx = rt ? new_ctx(rt) : NULL;
        char src[48];
        size_t before;
        if (!ctx) {
            check(0, "no runtime", k);
            return;
        }
        check(!eval(ctx, oom_prelude, sizeof oom_prelude - 1, "<oom prelude>", 0), "oom prelude", k);
        before = oomrt_refused;
        snprintf(src, sizeof src, "once(%ld);\n", k);
        done = 0;
        if (eval(ctx, src, strlen(src), "<once>", 0))
            JS_FreeValue(ctx, JS_GetException(ctx));
        if (js_std_loop(ctx) && JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        oomrt_fail_at = 0;
        if (oomrt_refused == before)
            clean++;
        else
            refusals++;
        done = 0;
        if (eval(ctx, sanity, sizeof sanity - 1, "<sanity>", 0))
            dump(ctx, "sanity");
        if (js_std_loop(ctx))
            dump(ctx, "sanity loop");
        check(done >= 1, "sound after a refused allocation", k);
        free_rt(rt, ctx);
    }
    check(refusals > 30 && clean >= 3, "the sweep reached the end of the scenario", refusals);
    printf("test_fiber_stack oom: %ld injected refusals\n", refusals);
}

int main(void)
{
    (void)oomrt_new;
    setvbuf(stdout, NULL, _IONBF, 0);
    alarm((unsigned)(120 * fk_env("DYN_FUZZ_ITERS", 1)));
    fk_init("test_fiber_stack");
    model_rng = fk_stream("model");
    if (fk_legacy() || fk_only("model")) {
        JSRuntime* rt = new_rt();
        JSContext* ctx = rt ? new_ctx(rt) : NULL;
        if (!ctx)
            return 1;
        run_lines(ctx, case_lines, sizeof case_lines / sizeof case_lines[0], "<cases>");
        free_rt(rt, ctx);
    }
    if (fk_legacy() || fk_only("end")) {
        interrupt_cases();
        late_interrupt_case();
        end_cases();
    }
    if (fk_legacy() || fk_only("oom"))
        oom_cases();
    printf("test_fiber_stack: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
