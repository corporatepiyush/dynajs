// covers: c:src/builtins/builtin-typed-array.c c:src/dyna-fiber.inc.c c:src/vm/interpreter.inc.c c:src/vm/tailcall.inc.c c:src/object/property_set_convert.inc.c -- the native-borrow guard never fails open
// The guard has no depth limit: ArrayBuffer transfer/resize and resource close() are refused while any running native call
// holds them, at any nesting depth, for every call shape that pushes a native frame, and after throw, interrupt, GC and
// stack overflow unwinds. Borrowing frames are a sorted epoch list (32 inline, then doubled; 8 bytes a frame), not a
// linked list: suspended fiber calls return in any order and a walk across fiber stacks was quadratic. A frame that
// cannot be recorded (allocation failure, injected here) keeps every borrowed object refused until it returns. Fiber
// calls release only their own borrows; two suspended holders both count; a resumed fiber gets its own native frame
// back (borrows after a resume are recorded) and never links to the returned launcher's frames.
// Known limits pinned below: a fiber entry's borrow with no native frame of its own ends with the launching call; one
// object shared by overlapping suspended calls can stay refused while an unrelated call between them is still running.
// The scripts are embedded (hold/res/borrowed are test natives); no clock. "model" is a seeded random sequence of nested
// host holds, suspended fiber holds, releases and loop spins checked against a holder count: held in the model must be
// refused (DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS scales, DYN_FUZZ_ONLY=model runs it alone).
#include "dyna-nat.h"
#include "dyna-libc.h"
#include "../lib/dyn-fuzzkit.h"
#include "../lib/dyn-oomrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails, checks, armed, done;
static JSClassID res_cid, exo_cid;
static JSValue gbuf = JS_UNDEFINED;

typedef struct {
    unsigned char* mem;
} res_t;

static fk_rng_t model_rng;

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
    return JS_NewUint32(ctx, (uint32_t)fk_iters(300));
}

static JSValue js_tally(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint32_t over, total;
    (void)this_val;
    (void)argc;
    if (JS_ToUint32(ctx, &over, argv[0]) || JS_ToUint32(ctx, &total, argv[1]))
        return JS_EXCEPTION;
    printf("test_native_borrow model: %u of %u free-in-model probes still refused (overlap interval)\n", over, total);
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

static JSValue js_report(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s = JS_ToCString(ctx, argv[1]);
    (void)this_val;
    (void)argc;
    if (!s)
        return JS_EXCEPTION;
    checks++;
    if (!JS_ToBool(ctx, argv[0])) {
        fails++;
        printf("FAIL: %s\n", s);
    }
    JS_FreeCString(ctx, s);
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

static JSValue js_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    armed = 1;
    return JS_UNDEFINED;
}

static JSValue js_gc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_UNDEFINED;
}

static JSValue js_hold(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    volatile uint8_t* p = JS_GetArrayBuffer(ctx, &n, argv[0]);
    JSValue r;
    (void)this_val;
    (void)argc;
    if (!p)
        return JS_EXCEPTION;
    r = JS_Call(ctx, argv[1], JS_UNDEFINED, 0, NULL);
    if (!JS_IsException(r) && n)
        (void)p[0];
    return r;
}

static JSValue js_hold1(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    (void)this_val;
    (void)argc;
    if (!JS_GetArrayBuffer(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue js_hold_then(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    JSValue r;
    (void)this_val;
    (void)argc;
    if (!JS_GetArrayBuffer(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    r = JS_Call(ctx, argv[1], JS_UNDEFINED, 0, NULL);
    if (JS_IsException(r))
        return r;
    JS_FreeValue(ctx, r);
    if (!JS_GetArrayBuffer(ctx, &n, argv[2]))
        return JS_EXCEPTION;
    return JS_Call(ctx, argv[3], JS_UNDEFINED, 0, NULL);
}

static JSValue js_holder_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    size_t n;
    (void)new_target;
    (void)argc;
    if (!JS_GetArrayBuffer(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    return JS_NewObject(ctx);
}

static JSValue js_acc_get(JSContext* ctx, JSValueConst this_val)
{
    size_t n;
    (void)this_val;
    return JS_GetArrayBuffer(ctx, &n, gbuf) ? JS_UNDEFINED : JS_EXCEPTION;
}

static JSValue js_acc_set(JSContext* ctx, JSValueConst this_val, JSValueConst v)
{
    size_t n;
    (void)this_val;
    return JS_GetArrayBuffer(ctx, &n, v) ? JS_UNDEFINED : JS_EXCEPTION;
}

static JSValue js_set_gbuf(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    JS_FreeValue(ctx, gbuf);
    gbuf = JS_DupValue(ctx, argv[0]);
    return JS_UNDEFINED;
}

static JSValue js_borrowed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    return JS_NewBool(ctx, JS_IsArrayBufferBorrowed(ctx, argv[0]));
}

static JSValue js_hold_ask(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    (void)this_val;
    (void)argc;
    if (!JS_GetArrayBuffer(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    return JS_NewBool(ctx, JS_IsArrayBufferBorrowed(ctx, argv[0]));
}

static JSValue js_hold_after(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    volatile uint8_t* p;
    JSValue r = dyn_fiber_await(ctx, JS_DupValue(ctx, argv[0]));
    (void)this_val;
    (void)argc;
    if (JS_IsException(r))
        return r;
    JS_FreeValue(ctx, r);
    p = JS_GetArrayBuffer(ctx, &n, argv[1]);
    if (!p)
        return JS_EXCEPTION;
    r = JS_Call(ctx, argv[2], JS_UNDEFINED, 0, NULL);
    if (JS_IsException(r))
        return r;
    JS_FreeValue(ctx, r);
    r = dyn_fiber_await(ctx, JS_DupValue(ctx, argv[3]));
    if (!JS_IsException(r) && n)
        (void)p[0];
    return r;
}

typedef struct {
    JSValue buf, gate;
} launch_t;

static JSValue launch_entry(JSContext* ctx, void* arg)
{
    launch_t* j = arg;
    size_t n;
    JSValue r = JS_GetArrayBuffer(ctx, &n, j->buf) ? dyn_fiber_await(ctx, JS_DupValue(ctx, j->gate)) : JS_EXCEPTION;
    JS_FreeValue(ctx, j->buf);
    JS_FreeValue(ctx, j->gate);
    free(j);
    return r;
}

static JSValue js_launch(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    launch_t* j = malloc(sizeof(*j));
    JSValue p;
    (void)this_val;
    (void)argc;
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->buf = JS_DupValue(ctx, argv[0]);
    j->gate = JS_DupValue(ctx, argv[1]);
    p = dyn_fiber_start(ctx, launch_entry, j);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, j->buf);
        JS_FreeValue(ctx, j->gate);
        free(j);
    }
    return p;
}

static JSValue call_entry(JSContext* ctx, void* arg)
{
    JSValue* fn = arg;
    JSValue r = JS_Call(ctx, *fn, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(ctx, *fn);
    free(fn);
    return r;
}

static JSValue js_launch_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue* fn = malloc(sizeof(*fn));
    JSValue p;
    (void)this_val;
    (void)argc;
    if (!fn)
        return JS_ThrowOutOfMemory(ctx);
    *fn = JS_DupValue(ctx, argv[0]);
    p = dyn_fiber_start(ctx, call_entry, fn);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, *fn);
        free(fn);
    }
    return p;
}

static JSValue js_await_throw(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue v = dyn_fiber_await(ctx, JS_DupValue(ctx, argv[0]));
    (void)this_val;
    (void)argc;
    if (JS_IsException(v))
        return v;
    JS_FreeValue(ctx, v);
    return JS_ThrowTypeError(ctx, "after resume");
}

static JSValue js_scrub(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    volatile uint8_t pad[1 << 19];
    size_t i;
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    for (i = 0; i < sizeof(pad); i++)
        pad[i] = 0xa5;
    return JS_NewInt32(ctx, pad[sizeof(pad) / 2]);
}

static JSValue js_hold_oom(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    uint8_t* data;
    (void)this_val;
    (void)argc;
    oomrt_cap = 0;
    data = JS_GetArrayBuffer(ctx, &n, argv[0]);
    oomrt_cap = (size_t)-1;
    if (!data)
        return JS_EXCEPTION;
    return JS_Call(ctx, argv[1], JS_UNDEFINED, 0, NULL);
}

static JSValue js_edges(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    char out[160];
    uint64_t a = 1, b = 1, c = 1;
    uint32_t sa = UINT32_MAX, sb = UINT32_MAX - 1, sc = 0;
    int none, all, point;
    (void)this_val;
    (void)argc;
    (void)argv;
    none = JS_IsNativeBorrowed(ctx, 0, UINT32_MAX);
    all = JS_IsNativeBorrowed(ctx, 1, UINT32_MAX);
    point = JS_IsNativeBorrowed(ctx, 1, 0);
    JS_NativeBorrow(ctx, &a, &sa);
    JS_NativeBorrow(ctx, &b, &sb);
    JS_NativeBorrow(ctx, &c, &sc);
    snprintf(out, sizeof(out), "%d %d %d %llu:%lu %llu:%lu %llu:%lu", none, all, point,
        (unsigned long long)a, (unsigned long)sa, (unsigned long long)b, (unsigned long)sb,
        (unsigned long long)c, (unsigned long)sc);
    return JS_NewString(ctx, out);
}

static JSValue js_hold_await(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    volatile uint8_t* p = JS_GetArrayBuffer(ctx, &n, argv[0]);
    JSValue r;
    (void)this_val;
    (void)argc;
    if (!p)
        return JS_EXCEPTION;
    r = dyn_fiber_await(ctx, JS_DupValue(ctx, argv[1]));
    if (!JS_IsException(r) && n)
        (void)p[0];
    return r;
}

static JSValue js_spin_hold(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    JSValue r = js_std_await(ctx, JS_DupValue(ctx, argv[0]));
    (void)this_val;
    (void)argc;
    if (JS_IsException(r))
        return r;
    JS_FreeValue(ctx, r);
    if (!JS_GetArrayBuffer(ctx, &n, argv[1]))
        return JS_EXCEPTION;
    return JS_Call(ctx, argv[2], JS_UNDEFINED, 0, NULL);
}

static void res_dispose(void* native)
{
    res_t* t = native;
    free(t->mem);
    free(t);
}

static const JSClassDef res_class = { "BorrowRes", .finalizer = dyn_res_finalizer };

static JSValue js_mkres(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    res_t* t = malloc(sizeof(*t));
    (void)this_val;
    (void)argc;
    (void)argv;
    if (!t || !(t->mem = calloc(1, 16))) {
        free(t);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_res_wrap(ctx, JS_UNDEFINED, res_cid, t, res_dispose);
}

static JSValue res_use(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, res_cid);
    res_t* t;
    JSValue v;
    (void)argc;
    if (!r)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, r);
    t = r->native;
    v = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, NULL);
    if (!JS_IsException(v))
        (void)*(volatile unsigned char*)t->mem;
    return v;
}

static JSValue res_use_await(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, argv[0], res_cid);
    res_t* t;
    JSValue v;
    (void)this_val;
    (void)argc;
    if (!r)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, r);
    t = r->native;
    v = dyn_fiber_await(ctx, JS_DupValue(ctx, argv[1]));
    if (!JS_IsException(v))
        (void)*(volatile unsigned char*)t->mem;
    return v;
}

static JSValue res_use_after(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r;
    res_t* t;
    JSValue v = dyn_fiber_await(ctx, JS_DupValue(ctx, argv[0]));
    (void)this_val;
    (void)argc;
    if (JS_IsException(v))
        return v;
    JS_FreeValue(ctx, v);
    r = dyn_res_get(ctx, argv[1], res_cid);
    if (!r)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, r);
    t = r->native;
    v = JS_Call(ctx, argv[2], JS_UNDEFINED, 0, NULL);
    if (JS_IsException(v))
        return v;
    JS_FreeValue(ctx, v);
    v = dyn_fiber_await(ctx, JS_DupValue(ctx, argv[3]));
    if (!JS_IsException(v))
        (void)*(volatile unsigned char*)t->mem;
    return v;
}

static JSValue res_held(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, argv[0], res_cid);
    (void)this_val;
    (void)argc;
    return r ? JS_NewBool(ctx, JS_IsNativeBorrowed(ctx, r->use_seq, r->use_span)) : JS_EXCEPTION;
}

static int exo_get_own(JSContext* ctx, JSPropertyDescriptor* desc, JSValueConst obj, JSAtom prop)
{
    const char* s = JS_AtomToCString(ctx, prop);
    int hit = s && !strcmp(s, "0");
    size_t n;
    (void)obj;
    JS_FreeCString(ctx, s);
    if (!s)
        return -1;
    if (!hit)
        return 0;
    if (!JS_GetArrayBuffer(ctx, &n, gbuf))
        return -1;
    if (desc) {
        desc->flags = JS_PROP_ENUMERABLE;
        desc->value = JS_NewInt32(ctx, 7);
        desc->getter = JS_UNDEFINED;
        desc->setter = JS_UNDEFINED;
    }
    return 1;
}

static JSClassExoticMethods exo_methods = { .get_own_property = exo_get_own };
static const JSClassDef exo_class = { "BorrowExotic", .exotic = &exo_methods };

static void global_fn(JSContext* ctx, JSValueConst g, const char* name, JSCFunction* f, int len)
{
    JS_SetPropertyStr(ctx, g, name, JS_NewCFunction(ctx, f, name, len));
}

static JSContext* new_ctx(JSRuntime* rt)
{
    static const JSCFunctionListEntry acc[] = { JS_CGETSET_DEF("x", js_acc_get, js_acc_set) };
    JSContext* ctx = JS_NewContext(rt);
    JSValue g, proto, o, ap, arr;
    if (!ctx)
        return NULL;
    js_nat_init_all(ctx);
    js_std_add_helpers(ctx, 0, NULL);
    JS_NewClassID(&res_cid);
    JS_NewClass(rt, res_cid, &res_class);
    proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, proto, "use", JS_NewCFunction(ctx, res_use, "use", 1));
    dyn_res_class_common(ctx, res_cid, proto);
    JS_SetClassProto(ctx, res_cid, proto);
    g = JS_GetGlobalObject(ctx);
    global_fn(ctx, g, "report", js_report, 2);
    global_fn(ctx, g, "done", js_done, 0);
    global_fn(ctx, g, "arm", js_arm, 0);
    global_fn(ctx, g, "gc", js_gc, 0);
    global_fn(ctx, g, "hold", js_hold, 2);
    global_fn(ctx, g, "hold1", js_hold1, 1);
    global_fn(ctx, g, "holdThen", js_hold_then, 4);
    global_fn(ctx, g, "setGbuf", js_set_gbuf, 1);
    global_fn(ctx, g, "borrowed", js_borrowed, 1);
    global_fn(ctx, g, "holdAsk", js_hold_ask, 1);
    global_fn(ctx, g, "holdAfter", js_hold_after, 4);
    global_fn(ctx, g, "useAfter", res_use_after, 4);
    global_fn(ctx, g, "heldRes", res_held, 1);
    global_fn(ctx, g, "launch", js_launch, 2);
    global_fn(ctx, g, "launchCall", js_launch_call, 1);
    global_fn(ctx, g, "awaitThrow", js_await_throw, 1);
    global_fn(ctx, g, "scrub", js_scrub, 0);
    global_fn(ctx, g, "holdOom", js_hold_oom, 2);
    global_fn(ctx, g, "edges", js_edges, 0);
    global_fn(ctx, g, "rnd", js_rnd, 1);
    global_fn(ctx, g, "rounds", js_rounds, 0);
    global_fn(ctx, g, "tally", js_tally, 2);
    global_fn(ctx, g, "holdAwait", js_hold_await, 2);
    global_fn(ctx, g, "spinHold", js_spin_hold, 3);
    global_fn(ctx, g, "mkres", js_mkres, 0);
    global_fn(ctx, g, "useAwait", res_use_await, 2);
    JS_SetPropertyStr(ctx, g, "Holder", JS_NewCFunction2(ctx, js_holder_ctor, "Holder", 1, JS_CFUNC_constructor, 0));
    o = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, o, acc, 1);
    JS_SetPropertyStr(ctx, g, "acc", o);
    JS_NewClassID(&exo_cid);
    JS_NewClass(rt, exo_cid, &exo_class);
    arr = JS_GetPropertyStr(ctx, g, "Array");
    ap = JS_GetPropertyStr(ctx, arr, "prototype");
    JS_SetPropertyStr(ctx, g, "exotic", JS_NewObjectProtoClass(ctx, ap, exo_cid));
    JS_FreeValue(ctx, ap);
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, g);
    return ctx;
}

static const char* const prelude_lines[] = {
    "import { offload } from \"dyna:async\";\n",
    "\n",
    "const T = (ok, name) => report(!!ok, name);\n",
    "const refused = (f) => {\n",
    "    try { f(); } catch (e) { return /in use by a running native call|while one of its methods is running/.test(e.message); }\n",
    "    return false;\n",
    "};\n",
    "const gate = () => { let open; const p = new Promise((r) => { open = r; }); return [p, open]; };\n",
    "const buf = () => new ArrayBuffer(8, { maxByteLength: 16 });\n",
    "const section = async (name, f) => {\n",
    "    try { await f(); } catch (e) { T(false, name + \" threw: \" + e.message); }\n",
    "};\n",
    "const released = (bufs, ress, name) => {\n",
    "    T(bufs.every((b) => !borrowed(b)), name + \": no buffer stays borrowed\");\n",
    "    for (const b of bufs) b.transfer();\n",
    "    for (const r of ress) r.close();\n",
    "    T(bufs.every((b) => b.detached) && ress.every((r) => r.closed), name + \": everything released\");\n",
    "};\n",
    "\n",
    "function nest(depth, probe) {\n",
    "    const bufs = [], ress = [];\n",
    "    const go = (i) => {\n",
    "        if (i === depth) return probe(bufs, ress);\n",
    "        const b = buf(), r = mkres();\n",
    "        bufs.push(b);\n",
    "        ress.push(r);\n",
    "        return hold(b, () => r.use(() => go(i + 1)));\n",
    "    };\n",
    "    go(0);\n",
    "    return [bufs, ress];\n",
    "}\n",
    "\n",
    "function nestBuf(depth, probe) {\n",
    "    const bufs = [];\n",
    "    const go = (i) => {\n",
    "        if (i === depth) return probe(bufs);\n",
    "        const b = buf();\n",
    "        bufs.push(b);\n",
    "        return hold(b, () => go(i + 1));\n",
    "    };\n",
    "    go(0);\n",
    "    return bufs;\n",
    "}\n",
    "\n",
    "function nestRes(depth, probe) {\n",
    "    const ress = [];\n",
    "    const go = (i) => {\n",
    "        if (i === depth) return probe(ress);\n",
    "        const r = mkres();\n",
    "        ress.push(r);\n",
    "        return r.use(() => go(i + 1));\n",
    "    };\n",
    "    go(0);\n",
    "    return ress;\n",
    "}\n",
    "\n",
};

static const char* const case_lines[] = {
    "for (const d of [1, 2, 31, 32, 33, 34, 64, 500]) await section(\"depth \" + d, async () => {\n",
    "    const bufs = nestBuf(d, (bs) => {\n",
    "        T(bs.every((b) => borrowed(b)), \"depth \" + d + \": every buffer is borrowed\");\n",
    "        for (const i of new Set([0, d >> 1, d - 1])) {\n",
    "            T(refused(() => bs[i].transfer()), \"depth \" + d + \": transfer of level \" + i + \" refused\");\n",
    "            T(refused(() => bs[i].resize(4)), \"depth \" + d + \": resize of level \" + i + \" refused\");\n",
    "        }\n",
    "    });\n",
    "    released(bufs, [], \"depth \" + d + \" buffers\");\n",
    "});\n",
    "\n",
    "for (const d of [1, 2, 31, 32, 33, 34, 64, 500]) await section(\"resource depth \" + d, async () => {\n",
    "    const ress = nestRes(d, (rs) => {\n",
    "        for (const i of new Set([0, d >> 1, d - 1]))\n",
    "            T(refused(() => rs[i].close()) && !rs[i].closed, \"depth \" + d + \": close of level \" + i + \" refused\");\n",
    "    });\n",
    "    released([], ress, \"depth \" + d + \" resources\");\n",
    "});\n",
    "\n",
    "await section(\"section 1\", async () => {\n",
    "    const [bufs, ress] = nest(80, (bs, rs) => {\n",
    "        gc();\n",
    "        T(bs.every((b) => borrowed(b)) && rs.every((r) => refused(() => r.close())), \"mixed 160 frames with a GC: all held\");\n",
    "    });\n",
    "    released(bufs, ress, \"mixed\");\n",
    "});\n",
    "\n",
    "await section(\"section 2\", async () => {\n",
    "    let kept;\n",
    "    let threw = false;\n",
    "    try { nest(50, (bs, rs) => { kept = [bs, rs]; throw new RangeError(\"deep\"); }); } catch (e) { threw = e.message === \"deep\"; }\n",
    "    T(threw, \"throw reached the caller\");\n",
    "    released(kept[0], kept[1], \"after a throw\");\n",
    "});\n",
    "\n",
    "await section(\"section 3\", async () => {\n",
    "    const bufs = [];\n",
    "    let name = \"\";\n",
    "    const go = () => { const b = buf(); bufs.push(b); hold(b, go); };\n",
    "    try { go(); } catch (e) { name = e.message; }\n",
    "    T(/stack/i.test(name) && bufs.length > 33, \"recursion to stack overflow: \" + bufs.length + \" levels\");\n",
    "    released(bufs, [], \"after stack overflow\");\n",
    "});\n",
    "\n",
    "await section(\"section 4\", async () => {\n",
    "    const o = { hold1, hold };\n",
    "    const shared = buf();\n",
    "    const shapes = {\n",
    "        \"plain call\": (b) => { hold1(b); },\n",
    "        \"method with one argument\": (b) => { o.hold1(b); },\n",
    "        \"method with extra arguments\": (b) => { o.hold1(b, 1, 2); },\n",
    "        \"Reflect.apply\": (b) => { Reflect.apply(hold1, null, [b]); },\n",
    "        \"call\": (b) => { hold1.call(null, b); },\n",
    "        \"bound\": (b) => { hold1.bind(null, b)(); },\n",
    "        \"forEach\": (b) => { [b].forEach(hold1.bind(null, b)); },\n",
    "        \"map native callback\": (b) => { [b].map(hold1); },\n",
    "        \"constructor\": (b) => { new Holder(b); },\n",
    "        \"getter\": (b) => { setGbuf(b); acc.x; },\n",
    "        \"setter\": (b) => { acc.x = b; },\n",
    "        \"generator\": (b) => { function* g() { o.hold1(b); yield 1; hold1(b); } for (const v of g()) T(!borrowed(b), \"generator: free at yield\"); },\n",
    "        \"async\": (b) => { (async () => { o.hold1(b); hold1(b); })(); },\n",
    "        \"generator, argument and local\": (b) => {\n",
    "            function* g(x) { o.hold1(x); T(!borrowed(x), \"generator argument: free on return\"); const y = x; o.hold1(y); T(!borrowed(y), \"generator local: free on return\"); }\n",
    "            [...g(b)];\n",
    "        },\n",
    "        \"async, argument and local\": (b) => {\n",
    "            (async (x) => { o.hold1(x); T(!borrowed(x), \"async argument: free on return\"); const y = x; o.hold1(y); T(!borrowed(y), \"async local: free on return\"); })(b);\n",
    "        },\n",
    "    };\n",
    "    for (const [name, f] of Object.entries(shapes)) {\n",
    "        const b = buf();\n",
    "        for (let k = 0; k < 3; k++) f(b);\n",
    "        T(!borrowed(b), \"shape \" + name + \": released on return\");\n",
    "        hold(shared, () => { f(b); T(!borrowed(b) && borrowed(shared), \"shape \" + name + \": released under an outer holder\"); });\n",
    "        T(!borrowed(shared), \"shape \" + name + \": outer released\");\n",
    "        b.transfer();\n",
    "    }\n",
    "    const gens = (function* () {\n",
    "        const b = buf();\n",
    "        const r = o.hold(b, () => borrowed(b) && refused(() => b.transfer()));\n",
    "        yield [r, borrowed(b)];\n",
    "    })().next().value;\n",
    "    T(gens[0] === true && gens[1] === false, \"generator method call: held during, free after\");\n",
    "    await (async () => {\n",
    "        const b = buf();\n",
    "        T(o.hold(b, () => refused(() => b.transfer())), \"async method call: held during\");\n",
    "        await null;\n",
    "        T(!borrowed(b), \"async method call: free after\");\n",
    "    })();\n",
    "});\n",
    "\n",
    "await section(\"section 5\", async () => {\n",
    "    const g = buf();\n",
    "    setGbuf(g);\n",
    "    const holes = [, 1, 2];\n",
    "    Object.setPrototypeOf(holes, exotic);\n",
    "    for (let k = 0; k < 3; k++)\n",
    "        T(holes.map((x) => x).join() === \"7,1,2\", \"iteration over an exotic prototype\");\n",
    "    T(!borrowed(g), \"an iteration frame releases its borrow\");\n",
    "    let during = false;\n",
    "    hold(buf(), () => { holes.forEach((x) => x); during = borrowed(g); });\n",
    "    T(!during && !borrowed(g), \"an iteration frame releases under an outer holder\");\n",
    "});\n",
    "\n",
    "for (const first of [0, 1]) await section(\"fibers 1, \" + first, async () => {\n",
    "    const gates = [gate(), gate()];\n",
    "    const bufs = [buf(), buf()];\n",
    "    const jobs = bufs.map((b, i) => offload(holdAwait, b, gates[i][0]));\n",
    "    T(borrowed(bufs[0]) && borrowed(bufs[1]), \"fibers: both suspended calls hold\");\n",
    "    gates[first][1]();\n",
    "    await jobs[first];\n",
    "    T(!borrowed(bufs[first]), \"fibers \" + first + \" first: the returned call released its own\");\n",
    "    T(borrowed(bufs[1 - first]) && refused(() => bufs[1 - first].transfer()), \"fibers \" + first + \" first: the other stays held\");\n",
    "    gates[1 - first][1]();\n",
    "    await jobs[1 - first];\n",
    "    released(bufs, [], \"fibers \" + first + \" first\");\n",
    "});\n",
    "\n",
    "for (const first of [0, 1]) await section(\"fibers 2, \" + first, async () => {\n",
    "    const gates = [gate(), gate()];\n",
    "    const b = buf();\n",
    "    const jobs = [0, 1].map((i) => offload(holdAwait, b, gates[i][0]));\n",
    "    gates[first][1]();\n",
    "    await jobs[first];\n",
    "    T(borrowed(b) && refused(() => b.transfer()) && refused(() => b.resize(2)), \"fibers share a buffer, \" + first + \" first: still held\");\n",
    "    gates[1 - first][1]();\n",
    "    await jobs[1 - first];\n",
    "    released([b], [], \"fibers share a buffer, \" + first + \" first\");\n",
    "\n",
    "    const g2 = [gate(), gate()];\n",
    "    const r = mkres();\n",
    "    const j2 = [0, 1].map((i) => offload(useAwait, r, g2[i][0]));\n",
    "    g2[first][1]();\n",
    "    await j2[first];\n",
    "    T(refused(() => r.close()) && !r.closed, \"fibers share a resource, \" + first + \" first: close refused\");\n",
    "    g2[1 - first][1]();\n",
    "    await j2[1 - first];\n",
    "    released([], [r], \"fibers share a resource, \" + first + \" first\");\n",
    "});\n",
    "\n",
    "await section(\"section 6\", async () => {\n",
    "    const [p, open] = gate();\n",
    "    const b = buf();\n",
    "    let job;\n",
    "    hold(b, () => { job = offload(holdAwait, b, p); });\n",
    "    T(borrowed(b) && refused(() => b.transfer()), \"host holder returned, fiber still holds\");\n",
    "    hold(b, () => T(borrowed(b), \"a later host holder sees it held\"));\n",
    "    T(borrowed(b), \"a later host holder returned, fiber still holds\");\n",
    "    open();\n",
    "    await job;\n",
    "    released([b], [], \"host and fiber\");\n",
    "});\n",
    "\n",
    "await section(\"section 7\", async () => {\n",
    "    const [p, open] = gate();\n",
    "    const x = buf(), a = buf(), c = buf();\n",
    "    const job = offload(holdAwait, x, p);\n",
    "    let inner = false;\n",
    "    hold(a, () => {\n",
    "        open();\n",
    "        spinHold(job, c, () => { inner = borrowed(c) && refused(() => c.transfer()) && refused(() => a.transfer()); });\n",
    "        T(borrowed(a) && !borrowed(c), \"after a spin: the outer call still holds, the spinner released\");\n",
    "    });\n",
    "    T(inner, \"a call that spun the loop while a fiber returned still holds what it borrows next\");\n",
    "    released([x, a, c], [], \"spin\");\n",
    "});\n",
    "\n",
    "await section(\"a holder does not refuse itself\", async () => {\n",
    "    const b = buf();\n",
    "    T(holdAsk(b) === false, \"own borrow only: not borrowed for the holder\");\n",
    "    hold(b, () => T(holdAsk(b) === true, \"an outer holder is seen by an inner holder\"));\n",
    "    released([b], [], \"self\");\n",
    "});\n",
    "\n",
    "await section(\"an older call joins a younger holder\", async () => {\n",
    "    const [p, open] = gate();\n",
    "    const a = buf(), y = buf(), z = buf();\n",
    "    let job;\n",
    "    holdThen(a, () => { job = offload(holdAwait, y, p); }, y, () => {\n",
    "        T(borrowed(y), \"older joins: held by both\");\n",
    "        open();\n",
    "        spinHold(job, z, () => T(borrowed(y) && refused(() => y.transfer()), \"older joins: still held after the younger holder returned\"));\n",
    "    });\n",
    "    T(!borrowed(y), \"older joins: free once both returned\");\n",
    "    released([a, y, z], [], \"older joins\");\n",
    "\n",
    "    const [p2, open2] = gate();\n",
    "    const b = buf(), w = buf();\n",
    "    let job2;\n",
    "    holdThen(b, () => { job2 = offload(holdAwait, w, p2); }, w, () => {});\n",
    "    T(borrowed(w) && refused(() => w.transfer()), \"older joins: the younger suspended holder still holds\");\n",
    "    open2();\n",
    "    await job2;\n",
    "    released([b, w], [], \"older joins, older returns first\");\n",
    "});\n",
    "\n",
    "await section(\"a borrow taken after a resume\", async () => {\n",
    "    for (const first of [0, 1]) {\n",
    "        const [p1, open1] = gate(), [p2, open2] = gate(), [seen, mark] = gate();\n",
    "        const x = buf(), r = mkres();\n",
    "        const job = first ? offload(holdAfter, p1, x, mark, p2) : offload(useAfter, p1, r, mark, p2);\n",
    "        open1();\n",
    "        await seen;\n",
    "        if (first)\n",
    "            T(borrowed(x) && refused(() => x.transfer()), \"after a resume: the buffer borrow belongs to the fiber call\");\n",
    "        else\n",
    "            T(heldRes(r) && refused(() => r.close()), \"after a resume: the resource hold belongs to the fiber call\");\n",
    "        open2();\n",
    "        await job;\n",
    "        released([x], first ? [] : [r], \"after a resume\");\n",
    "    }\n",
    "});\n",
    "\n",
    "await section(\"a resumed fiber never walks the dead launcher frames\", async () => {\n",
    "    const x = buf(), h = buf();\n",
    "    const gates = [gate(), gate()];\n",
    "    const stacks = [];\n",
    "    const jobs = [];\n",
    "    function deadLauncher(n) {\n",
    "        if (n) { holdThen(h, () => deadLauncher(n - 1), h, () => {}); return; }\n",
    "        jobs.push(launchCall(awaitThrow.bind(null, gates[0][0])));\n",
    "        jobs.push(launchCall(holdThen.bind(null, x, awaitThrow.bind(null, gates[1][0]), x, () => {})));\n",
    "    }\n",
    "    deadLauncher(100);\n",
    "    scrub();\n",
    "    T(borrowed(x), \"a suspended native-only chain keeps its borrow\");\n",
    "    const settled = jobs.map((j) => j.then(() => stacks.push(\"resolved\"), (e) => stacks.push(e.stack)));\n",
    "    gates[0][1]();\n",
    "    await settled[0];\n",
    "    scrub();\n",
    "    gates[1][1]();\n",
    "    try { spinHold(jobs[1], h, () => {}); } catch (e) { T(e.message === \"after resume\", \"the spun job rejects\"); }\n",
    "    await settled[1];\n",
    "    T(stacks.length === 2 && stacks.every((v) => v.includes(\"awaitThrow\") && !v.includes(\"deadLauncher\")), \"after resume: no frame of the returned launcher is walked\");\n",
    "    released([x, h], [], \"native-only chain\");\n",
    "});\n",
    "\n",
    "await section(\"span edges\", async () => {\n",
    "    const x = buf();\n",
    "    hold(x, () => {\n",
    "        const got = edges();\n",
    "        T(/^0 1 0 1:4294967295 1:4294967294 (?!1:)(\\d+):0$/.test(got), \"span 0, max-1 and max under another holder: \" + got);\n",
    "    });\n",
    "    const bare = edges();\n",
    "    T(/^0 0 0 (\\d+):0 \\1:0 \\1:0$/.test(bare), \"with no other holder every stored span collapses: \" + bare);\n",
    "});\n",
    "\n",
    "await section(\"many suspended holders leave in any order\", async () => {\n",
    "    const N = 300;\n",
    "    const bufs = Array.from({ length: N }, buf);\n",
    "    const gates = bufs.map(() => gate());\n",
    "    const jobs = bufs.map((b, i) => offload(holdAwait, b, gates[i][0]));\n",
    "    const live = new Set(bufs.keys());\n",
    "    const check = (what) => T(bufs.every((b, i) => borrowed(b) === live.has(i)), what);\n",
    "    const leave = async (i) => { gates[i][1](); await jobs[i]; live.delete(i); };\n",
    "    check(\"all held\");\n",
    "    for (let i = 0; i < 180; i++) { await leave(i); if (i % 30 === 29) check(\"oldest first \" + i); }\n",
    "    for (let i = N - 1; i >= 240; i--) { await leave(i); if (i % 20 === 0) check(\"newest first \" + i); }\n",
    "    for (let i = 181; i < 240; i += 2) await leave(i);\n",
    "    check(\"every other one\");\n",
    "    hold(bufs[0], () => T(borrowed(bufs[200]) && refused(() => bufs[200].transfer()), \"holders found past dead entries\"));\n",
    "    for (const i of [...live]) await leave(i);\n",
    "    check(\"all gone\");\n",
    "});\n",
    "\n",
    "await section(\"an entry's own borrow ends with the launching call\", async () => {\n",
    "    const [p, open] = gate();\n",
    "    const x = buf();\n",
    "    const job = launch(x, p);\n",
    "    T(!borrowed(x), \"an entry borrow without its own native frame is not carried past the launcher\");\n",
    "    open();\n",
    "    await job;\n",
    "    released([x], [], \"launch\");\n",
    "});\n",
    "\n",
    "await section(\"documented over-refusal between overlapping holders\", async () => {\n",
    "    const g = [gate(), gate(), gate()];\n",
    "    const x = buf(), y = buf();\n",
    "    const jobs = [x, y, x].map((b, i) => offload(holdAwait, b, g[i][0]));\n",
    "    for (const i of [0, 2]) {\n",
    "        g[i][1]();\n",
    "        await jobs[i];\n",
    "    }\n",
    "    T(borrowed(x), \"a live unrelated call between two holders keeps the buffer in use\");\n",
    "    g[1][1]();\n",
    "    await jobs[1];\n",
    "    released([x, y], [], \"over-refusal\");\n",
    "});\n",
    "\n",
    "done();\n",
};

static const char* const model_lines[] = {
    "import { offload } from \"dyna:async\";\n",
    "\n",
    "const K = 4, DEPTH = 7;\n",
    "const refused = (f) => {\n",
    "    try { f(); } catch (e) { return /in use by a running native call|while one of its methods is running/.test(e.message); }\n",
    "    return false;\n",
    "};\n",
    "const gate = () => { let open; const p = new Promise((r) => { open = r; }); return [p, open]; };\n",
    "let over = 0, overNested = 0, free = 0, probes = 0, bad = 0, ops = \"\";\n",
    "\n",
    "for (let round = rounds(); round > 0 && !bad; round--) {\n",
    "    const bufs = Array.from({ length: K }, () => new ArrayBuffer(8, { maxByteLength: 16 }));\n",
    "    const ress = Array.from({ length: K }, () => mkres());\n",
    "    const scratch = new ArrayBuffer(8);\n",
    "    const held = new Array(2 * K).fill(0);\n",
    "    const jobs = [];\n",
    "    ops = \"\";\n",
    "    const nested = round % 4 === 0;\n",
    "    let budget = 40;\n",
    "    const probe = (i) => {\n",
    "        const g = i < K ? borrowed(bufs[i]) : heldRes(ress[i - K]);\n",
    "        probes++;\n",
    "        if (held[i]) {\n",
    "            const ok = g && (i < K ? refused(() => bufs[i].transfer()) && refused(() => bufs[i].resize(4)) : refused(() => ress[i - K].close()));\n",
    "            if (!ok && !bad++)\n",
    "                report(false, \"model: object \" + i + \" has \" + held[i] + \" holders and is not refused after \" + ops);\n",
    "        } else {\n",
    "            free++;\n",
    "            if (g && nested) overNested++;\n",
    "            else if (g) over++;\n",
    "        }\n",
    "    };\n",
    "    const check = () => { for (let i = 0; i < 2 * K; i++) probe(i); };\n",
    "    const take = () => jobs.splice(rnd(jobs.length), 1)[0];\n",
    "    const step = (depth) => {\n",
    "        for (let n = 1 + rnd(4); n > 0 && !bad && budget > 0; n--, budget--) {\n",
    "            const op = rnd(nested ? 2 : 5), i = rnd(2 * K);\n",
    "            ops += \" \" + depth + \":\" + op + \"/\" + i;\n",
    "            if (op === 0 && depth < DEPTH) {\n",
    "                held[i]++;\n",
    "                if (i < K) hold(bufs[i], () => step(depth + 1));\n",
    "                else ress[i - K].use(() => step(depth + 1));\n",
    "                held[i]--;\n",
    "            } else if (op === 1 && depth < DEPTH) {\n",
    "                const k = rnd(K), j = rnd(K);\n",
    "                held[k]++;\n",
    "                holdThen(bufs[k], () => { step(depth + 1); held[j]++; }, bufs[j], () => step(depth + 1));\n",
    "                held[k]--;\n",
    "                held[j]--;\n",
    "            } else if (op === 2 && jobs.length < 6) {\n",
    "                const [p, open] = gate();\n",
    "                held[i]++;\n",
    "                jobs.push({ i, open, done: i < K ? offload(holdAwait, bufs[i], p) : offload(useAwait, ress[i - K], p) });\n",
    "            } else if (op === 3 && jobs.length) {\n",
    "                const j = take();\n",
    "                held[j.i]--;\n",
    "                j.open();\n",
    "                spinHold(j.done, scratch, () => {});\n",
    "            }\n",
    "            check();\n",
    "        }\n",
    "    };\n",
    "    step(0);\n",
    "    while (jobs.length && !bad) {\n",
    "        const j = take();\n",
    "        j.open();\n",
    "        await j.done;\n",
    "        held[j.i]--;\n",
    "        check();\n",
    "        step(0);\n",
    "    }\n",
    "    for (let i = 0; i < K && !bad; i++) {\n",
    "        if (borrowed(bufs[i]) || heldRes(ress[i])) { report(false, \"model: still held after every call returned \" + ops); bad++; }\n",
    "        bufs[i].transfer();\n",
    "        ress[i].close();\n",
    "    }\n",
    "}\n",
    "report(!bad && probes > 1000, \"model: ran \" + probes + \" probes\");\n",
    "report(overNested === 0, \"model: nesting alone is exact, over-refused \" + overNested);\n",
    "tally(over, free);\n",
    "done();\n",
};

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

static void run_script(JSContext* ctx, const char* const* head, size_t nhead,
    const char* const* lines, size_t count, const char* name)
{
    size_t i, n = 0, cap = 0;
    char* src;
    JSValue v;
    for (i = 0; i < nhead; i++)
        cap += strlen(head[i]);
    for (i = 0; i < count; i++)
        cap += strlen(lines[i]);
    src = malloc(cap + 1);
    if (!src) {
        printf("FAIL: out of memory for the case script\n");
        fails++;
        return;
    }
    for (i = 0; i < nhead; i++) {
        memcpy(src + n, head[i], strlen(head[i]));
        n += strlen(head[i]);
    }
    for (i = 0; i < count; i++) {
        memcpy(src + n, lines[i], strlen(lines[i]));
        n += strlen(lines[i]);
    }
    src[n] = 0;
    done = 0;
    v = JS_Eval(ctx, src, n, name, JS_EVAL_TYPE_MODULE);
    free(src);
    if (JS_IsException(v))
        dump(ctx, "module");
    JS_FreeValue(ctx, v);
    if (js_std_loop(ctx))
        dump(ctx, "loop");
    checks++;
    if (done != 1) {
        printf("FAIL: %s did not finish\n", name);
        fails++;
    }
}

static const char* const oom_lines[] = {
    "await section(\"an unrecorded holder keeps the guard closed\", async () => {\n",
    "    const stale = buf(), x = buf(), held = [];\n",
    "    hold(stale, () => {});\n",
    "    const nest = (n, fn) => {\n",
    "        if (!n) return fn();\n",
    "        const b = buf();\n",
    "        held.push(b);\n",
    "        hold(b, () => nest(n - 1, fn));\n",
    "    };\n",
    "    nest(32, () => {\n",
    "        holdOom(x, () => {\n",
    "            T(refused(() => x.transfer()), \"the unrecorded holder's buffer is refused\");\n",
    "            T(refused(() => stale.transfer()), \"every borrowed object is refused while a holder is unrecorded\");\n",
    "            nest(3, () => T(held.every((b) => refused(() => b.transfer())), \"recorded holders stay refused\"));\n",
    "        });\n",
    "        T(borrowed(held[0]) && refused(() => held[31].transfer()), \"recorded holders survive the unrecorded return\");\n",
    "    });\n",
    "    released([x, stale, ...held], [], \"after the unrecorded holder\");\n",
    "});\n",
    "\n",
    "await section(\"allocation failure on a heap list keeps it closed\", async () => {\n",
    "    const x = buf(), held = [];\n",
    "    const nest = (n, fn) => {\n",
    "        if (!n) return fn();\n",
    "        const b = buf();\n",
    "        held.push(b);\n",
    "        hold(b, () => nest(n - 1, fn));\n",
    "    };\n",
    "    nest(512, () => holdOom(x, () => T(refused(() => x.transfer()), \"refused past a failed doubling\")));\n",
    "    released([x, ...held], [], \"after a failed doubling\");\n",
    "});\n",
    "\n",
    "done();\n",
};

static void oom_cases(void)
{
    JSRuntime* rt;
    JSContext* ctx;
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    rt = oomrt_new();
    unsetenv("DYNAJS_MALLOC_POOLS");
    checks++;
    if (!rt) {
        printf("FAIL: no capped runtime\n");
        fails++;
        return;
    }
    js_std_init_handlers(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    JS_SetMaxStackSize(rt, 6 << 20);
    ctx = new_ctx(rt);
    if (ctx) {
        run_script(ctx, prelude_lines, sizeof prelude_lines / sizeof prelude_lines[0], oom_lines, sizeof oom_lines / sizeof oom_lines[0], "<oom cases>");
        checks++;
        if (!oomrt_refused) {
            printf("FAIL: no allocation was refused\n");
            fails++;
        }
        js_std_free_handlers(rt);
        JS_FreeContext(ctx);
    } else {
        printf("FAIL: no capped context\n");
        fails++;
    }
    JS_FreeRuntime(rt);
}

static void interrupted(JSContext* ctx)
{
    static const char deep[] = "var kept = [];\n"
                               "(function go(i) { const b = new ArrayBuffer(8), r = mkres(); kept.push([b, r]);\n"
                               "  if (i === 100) { arm(); for (;;) {} }\n"
                               "  hold(b, () => r.use(() => go(i + 1))); })(0);\n";
    static const char after[] = "report(kept.length === 101, 'interrupt reached the innermost level');\n"
                                "report(kept.every(([b]) => !borrowed(b)), 'interrupt: no buffer stays borrowed');\n"
                                "for (const [b, r] of kept) { b.transfer(); r.close(); }\n"
                                "report(kept.every(([b, r]) => b.detached && r.closed), 'interrupt: all released');\n";
    JSValue v = JS_Eval(ctx, deep, sizeof deep - 1, "<deep>", 0);
    checks++;
    if (!JS_IsException(v) || !JS_HasUncatchableException(ctx)) {
        printf("FAIL: the interrupt did not end the nested eval\n");
        fails++;
    }
    if (JS_IsException(v))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    v = JS_Eval(ctx, after, sizeof after - 1, "<after>", 0);
    if (JS_IsException(v))
        dump(ctx, "after interrupt");
    JS_FreeValue(ctx, v);
}

int main(void)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    if (!rt)
        return 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    alarm((unsigned)(60 * fk_env("DYN_FUZZ_ITERS", 1)));
    js_std_init_handlers(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    JS_SetInterruptHandler(rt, handler, NULL);
    JS_SetMaxStackSize(rt, 6 << 20);
    ctx = new_ctx(rt);
    if (!ctx)
        return 1;
    fk_init("test_native_borrow");
    if (fk_legacy()) {
        run_script(ctx, prelude_lines, sizeof prelude_lines / sizeof prelude_lines[0], case_lines, sizeof case_lines / sizeof case_lines[0], "<cases>");
        interrupted(ctx);
    }
    if (fk_only("model")) {
        model_rng = fk_stream("model");
        run_script(ctx, NULL, 0, model_lines, sizeof model_lines / sizeof model_lines[0], "<model>");
    }
    JS_FreeValue(ctx, gbuf);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    if (fk_legacy())
        oom_cases();
    printf("test_native_borrow: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
