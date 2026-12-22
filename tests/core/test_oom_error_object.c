// covers: c:src/object/shapes_objects_gc.inc.c c:src/mm/js_malloc.inc.c c:src/vm/interpreter.inc.c c:src/serialize/bc_write.inc.c c:src/parser/parser.inc.c c:src/builtins/builtin-regexp.c c:src/builtins/builtin-promise.c c:src/serialize/bc_read.inc.c -- out-of-memory paths on a capped allocator
// Out-of-memory error objects on a capped runtime. The runtime
// is built on tests/lib/dyn-oomrt.h (public JS_NewRuntime2), capped at the live heap plus a swept headroom:
//  null:      an out-of-memory throw is never null (JS_ThrowError2 falls back to the context's preallocated InternalError);
//  await:     a failed await setup throws into the async function at the await (its catch runs; the result promise is
//             never rejected with the frame still suspended);
//  instanceof: `e instanceof InternalError` allocates nothing (Function.prototype[Symbol.hasInstance] is built eagerly);
//  module:    a module whose body fills the heap before its first await settles (no promise reaction is lost when a
//             settle cannot allocate its job)
//  (run with UBSAN_OPTIONS=halt_on_error=1: the sweep reaches the tail-call value stack before its first chunk, where
//  js_tcv_push must not form NULL + n)
//  module-nth: the Nth allocation of a parent+child TLA module evaluation fails, for every N (the child has a
//             constant object, a 40-variable function, a nested global reference and a sloppy indirect eval with a
//             `with` closure, so the parser's optional tables and closure-variable paths are swept too; a handler attach,
//             an async-module start or a settle handler that cannot allocate rejects or reports, never pends silently);
//  direct-eval: every allocation of a running function's direct eval (compile and run) fails in turn: InternalError or
//             the unrefused result, nothing pending after a success, no atom or malloc count drift;
//  settle:    settling a promise with jobs refused (all of them, or every other one) loses no reaction, keeps their
//             order among other jobs, does not throw, and a thenable whose job is refused rejects instead of pending;
//  bcstring:  JS_ReadObject checks a string's declared length against the bytes left before allocating it.
//  longmsg:   a JS_Throw*Error message of any length (0..4096 bytes, embedded NUL) is kept whole; when the long-format
//             buffer cannot be allocated the first 255 bytes are kept and nothing else is thrown.
//  atom:      an atom-table growth that cannot allocate throws (JS_NewAtom, JS_NewAtomUInt32, JS_GetPropertyStr,
//             JS_SetPropertyStr never fail with nothing pending);
//  reaction:  JS_NewPromiseReaction in a fresh runtime throws when any of its allocations (class registration included) fails;
//  combinator-nth: the Nth allocation of Promise.all/allSettled/any/race over a mixed iterable fails, for every N; no
//             element function is leaked (JS_FreeRuntime asserts an empty gc_obj_list) and nothing stays pending silently.
//  array-ctor: every allocation of an Array construction fails in turn (shrinking reallocs too): an Error or an array;
//  combinator-settle: the Nth, or every, allocation of a combinator and its element jobs fails: never left pending;
//  combinator-throwing-resolve: an error thrown by the caller's own resolve propagates and rejects nothing;
//  compile:   every allocation of a compile fails in turn (pools off): no atom or malloc count drift, nothing pending after a
//             success, a successful compile runs like the unrefused one, and out of memory is never a SyntaxError;
//  error-ctor: every allocation of new Error / AggregateError / SuppressedError, and of an error thrown by a native or
//             by the interpreter and caught, fails in turn: it throws, or returns an error with nothing pending and a
//             readable stack.
// Usage: test_oom_error_object [CASE-SUBSTRING]; OOM_PROG=<tag> runs one compile program, OOM_BT=1 prints refusal stacks
#include "dynajs.h"
#include "../lib/dyn-oomrt.h"
#include <stdio.h>
#include <string.h>

static int fails, checks;

static void check(int ok, const char* name, const char* what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("FAIL: %s: %s\n", name, what);
    }
}

static size_t used(JSRuntime* rt)
{
    JSMemoryUsage mu;
    JS_RunGC(rt);
    JS_ComputeMemoryUsage(rt, &mu);
    return (size_t)mu.malloc_size;
}

static void drain(JSRuntime* rt)
{
    JSContext* c;
    for (;;) {
        int r = JS_ExecutePendingJob(rt, &c);
        if (r == 0)
            break;
        if (r < 0)
            JS_FreeValue(c, JS_GetException(c));
    }
}

static JSValue run(JSContext* ctx, const char* src, int flags)
{
    return JS_Eval(ctx, src, strlen(src), "<oom>", flags);
}

static JSValue get(JSContext* ctx, const char* name)
{
    JSValue g = JS_GetGlobalObject(ctx), v = JS_GetPropertyStr(ctx, g, name);
    JS_FreeValue(ctx, g);
    return v;
}

static void case_null(void)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = JS_NewContext(rt);
    JSValue f;
    size_t head;
    long nulls = 0, errs = 0, oks = 0;
    JS_FreeValue(ctx, run(ctx, "globalThis.f = () => { const a = []; for (let i = 0; i < 96; i++) a.push({ i, s: 'k' + i }); return a.length; };", JS_EVAL_TYPE_GLOBAL));
    f = get(ctx, "f");
    for (head = 0; head < 64 * 1024; head += 16) {
        JSValue v;
        oomrt_cap = used(rt) + head;
        v = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
        oomrt_cap = (size_t)-1;
        if (JS_IsException(v)) {
            JSValue e = JS_GetException(ctx);
            if (JS_IsNull(e))
                nulls++;
            else if (JS_IsError(ctx, e))
                errs++;
            JS_FreeValue(ctx, e);
        } else
            oks++;
        JS_FreeValue(ctx, v);
    }
    printf("null: %ld errors, %ld null throws, %ld completed\n", errs, nulls, oks);
    check(nulls == 0, "null", "no out-of-memory throw is null");
    check(errs > 0 && oks > 0, "null", "the sweep crosses the failure boundary");
    JS_FreeValue(ctx, f);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static void case_await(void)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = JS_NewContext(rt);
    JSValue g, gl;
    size_t head;
    long bad = 0, caught = 0, resumed = 0;
    JS_FreeValue(ctx, run(ctx, "globalThis.st = 0; globalThis.g = async () => { let s = 0; try { await null; s = 1; } catch (e) { s = 2; } st = s; return s; };", JS_EVAL_TYPE_GLOBAL));
    g = get(ctx, "g");
    gl = JS_GetGlobalObject(ctx);
    for (head = 0; head < 32 * 1024; head += 8) {
        JSValue p, st;
        int32_t s = -1;
        JS_SetPropertyStr(ctx, gl, "st", JS_NewInt32(ctx, 0));
        oomrt_cap = used(rt) + head;
        p = JS_Call(ctx, g, JS_UNDEFINED, 0, NULL);
        oomrt_cap = (size_t)-1;
        if (JS_IsException(p)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            continue;
        }
        drain(rt);
        st = get(ctx, "st");
        if (JS_ToInt32(ctx, &s, st) < 0)
            s = -1;
        JS_FreeValue(ctx, st);
        if (JS_PromiseState(ctx, p) == JS_PROMISE_REJECTED && s == 0)
            bad++;
        if (s == 2)
            caught++;
        if (s == 1)
            resumed++;
        JS_FreeValue(ctx, p);
    }
    printf("await: %ld caught at the await, %ld resumed, %ld rejected with the frame suspended\n", caught, resumed, bad);
    check(bad == 0, "await", "no result promise is rejected while its frame is still suspended");
    check(caught > 0 && resumed > 0, "await", "a failed await setup is caught inside the function");
    JS_FreeValue(ctx, gl);
    JS_FreeValue(ctx, g);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static void case_instanceof(void)
{
    size_t head;
    long bad = 0, runs = 0;
    for (head = 0; head < 4096; head += 64) {
        JSRuntime* rt = oomrt_new();
        JSContext* ctx = JS_NewContext(rt);
        JSValue h, v;
        JS_FreeValue(ctx, run(ctx, "globalThis.ex = new InternalError('x'); globalThis.h = () => ex instanceof InternalError;", JS_EVAL_TYPE_GLOBAL));
        h = get(ctx, "h");
        oomrt_cap = used(rt) + head;
        v = JS_Call(ctx, h, JS_UNDEFINED, 0, NULL);
        oomrt_cap = (size_t)-1;
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            bad++;
        } else if (!JS_ToBool(ctx, v))
            bad++;
        runs++;
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, h);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
    printf("instanceof: %ld runs, %ld failed at a full heap\n", runs, bad);
    check(bad == 0, "instanceof", "the first instanceof at a full heap allocates nothing");
}

static void case_module(void)
{
    static const char src[] = "let hog = []; try { for (;;) hog.push(new Array(256).fill(1.5)); } catch (e) {} try { for (;;) hog.push([1]); } catch (e) {} await null; hog = null;";
    size_t mb;
    long pending = 0, runs = 0;
    for (mb = 1; mb <= 16; mb *= 2) {
        JSRuntime* rt = oomrt_new();
        JSContext* ctx = JS_NewContext(rt);
        JSValue v;
        oomrt_cap = used(rt) + mb * 1024 * 1024;
        v = JS_Eval(ctx, src, sizeof src - 1, "<oom-module>", JS_EVAL_TYPE_MODULE);
        oomrt_cap = (size_t)-1;
        if (JS_IsException(v))
            JS_FreeValue(ctx, JS_GetException(ctx));
        else {
            drain(rt);
            if (JS_PromiseState(ctx, v) == JS_PROMISE_PENDING)
                pending++;
        }
        runs++;
        JS_FreeValue(ctx, v);
        drain(rt);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
    printf("module: %ld runs, %ld left pending with no work\n", runs, pending);
    check(pending == 0, "module", "a module that fills the heap before its first await settles");
}

static const char nth_child_src[] = "const K = { a: 1, b: 's', c: 2.5 }; "
    "function big(x) { let v0 = 0, v1 = 1, v2 = 2, v3 = 3, v4 = 4, v5 = 5, v6 = 6, v7 = 7, v8 = 8, v9 = 9, v10 = 10, v11 = 11, v12 = 12, v13 = 13, v14 = 14, v15 = 15, v16 = 16, v17 = 17, v18 = 18, v19 = 19, v20 = 20, v21 = 21, v22 = 22, v23 = 23, v24 = 24, v25 = 25, v26 = 26, v27 = 27, v28 = 28, v29 = 29, v30 = 30, v31 = 31, v32 = 32, v33 = 33, v34 = 34, v35 = 35, v36 = 36, v37 = 37, v38 = 38, v39 = 39; { let inner = x; v0 += inner; } return v0 + v39 + K.a + K.c; } "
    "const g = () => globalThis.Math; "
    "(0, eval)('var wo = { v: 1 }; with (wo) { (function () { return v; })(); }'); "
    "await null; globalThis.c = big(1) + g().abs(-1);";

static JSModuleDef* nth_loader(JSContext* ctx, const char* name, void* opaque)
{
    JSValue v;
    (void)opaque;
    if (strcmp(name, "child") != 0) {
        JS_ThrowReferenceError(ctx, "no module %s", name);
        return NULL;
    }
    v = JS_Eval(ctx, nth_child_src, sizeof nth_child_src - 1, "child", JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(v))
        return NULL;
    {
        JSModuleDef* m = (JSModuleDef*)JS_VALUE_GET_PTR(v);
        JS_FreeValue(ctx, v);
        return m;
    }
}

static void case_module_nth(void)
{
    static const char src[] = "import \"child\"; await null; globalThis.p = 1;";
    long n, silent = 0, runs = 0, rejected = 0, settled = 0, stale = 0;
    for (n = 1; n < 20000; n++) {
        JSRuntime* rt = oomrt_new();
        JSContext* ctx = JS_NewContext(rt);
        JSContext* c;
        JSValue v;
        size_t refused0 = oomrt_refused;
        int job_errors = 0, guard, r;
        JS_SetModuleLoaderFunc(rt, NULL, nth_loader, NULL);
        oomrt_fail_at = n;
        v = JS_Eval(ctx, src, sizeof src - 1, "<nth>", JS_EVAL_TYPE_MODULE);
        if (!JS_IsException(v) && JS_HasException(ctx))
            stale++;
        for (guard = 0; guard < 1000; guard++) {
            r = JS_ExecutePendingJob(rt, &c);
            if (r == 0)
                break;
            if (r < 0) {
                job_errors++;
                JS_FreeValue(c, JS_GetException(c));
            }
        }
        oomrt_fail_at = 0;
        runs++;
        if (JS_IsException(v)) {
            rejected++;
            JS_FreeValue(ctx, JS_GetException(ctx));
        } else if (JS_PromiseState(ctx, v) == JS_PROMISE_PENDING) {
            if (!job_errors)
                silent++;
        } else {
            settled++;
        }
        JS_FreeValue(ctx, v);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
        if (oomrt_refused == refused0)
            break;
    }
    printf("module-nth: %ld runs (%ld threw, %ld settled), %ld left pending with no error reported, %ld left an exception pending\n", runs, rejected, settled, silent, stale);
    check(n < 20000, "module-nth", "the sweep reached an allocation count that needs no refusal");
    check(silent == 0, "module-nth", "no failed allocation during module evaluation leaves the promise pending silently");
    check(stale == 0, "module-nth", "a successful evaluation leaves no exception pending");
}

static void case_bcstring(void)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = JS_NewContext(rt);
    JSValue s = JS_NewString(ctx, "x"), v;
    size_t n = 0, refused;
    uint8_t* buf = JS_WriteObject(ctx, &n, s, 0);
    uint8_t* big = NULL;
    static const uint8_t leb[] = { 0x80, 0x80, 0x80, 0x80, 0x02 };
    JS_FreeValue(ctx, s);
    check(buf && n >= 2 && buf[n - 2] == 0x02 && buf[n - 1] == 'x', "bcstring", "a one-char string ends in its length 2 and the char");
    if (buf && n >= 2) {
        big = malloc(n + sizeof leb);
        if (!big) {
            js_free(ctx, buf);
            JS_FreeContext(ctx);
            JS_FreeRuntime(rt);
            return;
        }
        memcpy(big, buf, n - 2);
        memcpy(big + n - 2, leb, sizeof leb);
        big[n - 2 + sizeof leb] = 'x';
        oomrt_cap = used(rt) + 256 * 1024;
        refused = oomrt_refused;
        v = JS_ReadObject(ctx, big, n - 1 + sizeof leb, 0);
        refused = oomrt_refused - refused;
        oomrt_cap = (size_t)-1;
        check(JS_IsException(v), "bcstring", "a string longer than its input is refused");
        if (JS_IsException(v))
            JS_FreeValue(ctx, JS_GetException(ctx));
        else
            JS_FreeValue(ctx, v);
        printf("bcstring: %zu allocations refused while reading a 2^28-char string from %zu bytes\n", refused, n - 1 + sizeof leb);
        check(refused == 0, "bcstring", "the declared length is checked before the string is allocated");
        free(big);
    }
    js_free(ctx, buf);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static long longmsg_expect(JSContext* ctx, const char* tag, const char* name, const char* exp, size_t L)
{
    JSValue e = JS_GetException(ctx), m, nm;
    const char *s, *ns;
    size_t n = (size_t)-1;
    long ok;
    check(!JS_HasException(ctx), tag, "no exception stays pending after the throw is taken");
    m = JS_GetPropertyStr(ctx, e, "message");
    nm = JS_GetPropertyStr(ctx, e, "name");
    s = JS_ToCStringLen(ctx, &n, m);
    if (!s)
        JS_FreeValue(ctx, JS_GetException(ctx));
    ns = JS_ToCString(ctx, nm);
    if (!ns)
        JS_FreeValue(ctx, JS_GetException(ctx));
    ok = s && ns && n == L && !memcmp(s, exp, L) && !strcmp(ns, name);
    if (!ok)
        printf("longmsg %s: got name=%s len=%zu want %s len=%zu\n", tag, ns ? ns : "?", n, name, L);
    check((int)ok, tag, "the message keeps every formatted byte");
    JS_FreeCString(ctx, s);
    JS_FreeCString(ctx, ns);
    JS_FreeValue(ctx, m);
    JS_FreeValue(ctx, nm);
    JS_FreeValue(ctx, e);
    return ok;
}

static void case_longmsg(void)
{
    static char big[4200], exp[4200];
    static const size_t lens[] = { 0, 1, 254, 255, 256, 257, 511, 512, 4096 };
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = JS_NewContext(rt);
    size_t i, refused;
    long k, full = 0, cut = 0, oom = 0, other = 0;
    for (i = 0; i < sizeof big - 1; i++)
        big[i] = (char)(0x21 + (int)(i % 90));
    for (i = 0; i < sizeof lens / sizeof lens[0]; i++) {
        char tag[48];
        char save = big[lens[i]];
        big[lens[i]] = 0;
        snprintf(tag, sizeof tag, "longmsg-%zu", lens[i]);
        JS_ThrowTypeError(ctx, "%s", big);
        longmsg_expect(ctx, tag, "TypeError", big, lens[i]);
        big[lens[i]] = save;
    }
    JS_ThrowTypeError(ctx, "a%cb", 0);
    longmsg_expect(ctx, "longmsg-nul", "TypeError", "a\0b", 3);
    memcpy(exp, big, 300);
    exp[300] = 0;
    memcpy(exp + 301, "tail", 4);
    JS_ThrowRangeError(ctx, "%.300s%c%s", big, 0, "tail");
    longmsg_expect(ctx, "longmsg-nul-long", "RangeError", exp, 305);
    memcpy(exp, big, 4096);
    big[4096] = 0;
    refused = oomrt_refused;
    oomrt_fail_at = 1;
    JS_ThrowTypeError(ctx, "%s", big);
    oomrt_fail_at = 0;
    check(oomrt_refused == refused + 1, "longmsg-oom", "the long-format buffer allocation was the one refused");
    longmsg_expect(ctx, "longmsg-oom", "TypeError", big, 255);
    for (k = 1; k <= 64; k++) {
        JSValue e, m;
        const char* s;
        size_t n = 0;
        oomrt_fail_at = k;
        JS_ThrowTypeError(ctx, "%s", big);
        oomrt_fail_at = 0;
        e = JS_GetException(ctx);
        check(!JS_HasException(ctx), "longmsg-nth", "no exception stays pending after the throw is taken");
        check(JS_IsObject(e), "longmsg-nth", "a throw under a failing allocation still throws an object");
        m = JS_GetPropertyStr(ctx, e, "message");
        s = JS_ToCStringLen(ctx, &n, m);
        if (!s)
            JS_FreeValue(ctx, JS_GetException(ctx));
        if (s && n == 4096 && !memcmp(s, big, n))
            full++;
        else if (s && n == 255 && !memcmp(s, big, n))
            cut++;
        else if (s && (n == 0 || !strcmp(s, "out of memory")))
            oom++;
        else
            other++;
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, m);
        JS_FreeValue(ctx, e);
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
    }
    printf("longmsg-nth: full=%ld cut=%ld oom=%ld other=%ld\n", full, cut, oom, other);
    check(other == 0 && cut >= 1 && full >= 1, "longmsg-nth", "each failing allocation yields the full, the 255-byte or the out-of-memory message");
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static void case_combinator_nth(void)
{
    static const char* const srcs[] = {
        "Promise.all([1, Promise.resolve(2), 3]).then((v) => { globalThis.r = v; }, (e) => { globalThis.r = e; });",
        "Promise.allSettled([1, Promise.resolve(2), Promise.reject(3)]).then((v) => { globalThis.r = v; }, (e) => { globalThis.r = e; });",
        "Promise.any([Promise.reject(1), 2, Promise.resolve(3)]).then((v) => { globalThis.r = v; }, (e) => { globalThis.r = e; });",
        "Promise.race([Promise.resolve(1), 2]).then((v) => { globalThis.r = v; }, (e) => { globalThis.r = e; });",
    };
    size_t k;
    for (k = 0; k < sizeof srcs / sizeof srcs[0]; k++) {
        long n, runs = 0, stale = 0;
        for (n = 1; n < 20000; n++) {
            JSRuntime* rt = oomrt_new();
            JSContext* ctx = JS_NewContext(rt);
            JSValue v;
            size_t refused0 = oomrt_refused;
            oomrt_fail_at = n;
            v = run(ctx, srcs[k], JS_EVAL_TYPE_GLOBAL);
            if (!JS_IsException(v) && JS_HasException(ctx))
                stale++;
            if (JS_IsException(v))
                JS_FreeValue(ctx, JS_GetException(ctx));
            JS_FreeValue(ctx, v);
            drain(rt);
            oomrt_fail_at = 0;
            runs++;
            JS_FreeContext(ctx);
            JS_FreeRuntime(rt);
            if (oomrt_refused == refused0)
                break;
        }
        printf("combinator-nth %zu: %ld runs\n", k, runs);
        check(n < 20000, "combinator-nth", "the sweep reached an allocation count that needs no refusal");
        check(stale == 0, "combinator-nth", "a successful evaluation leaves no exception pending");
    }
}

static void case_array_ctor(void)
{
    static const char* const progs[] = {
        "globalThis.f = () => new Array();",
        "globalThis.f = () => new Array(3);",
        "globalThis.f = () => new Array(1, 2, 3);",
        "class A extends Array {} globalThis.keep = Object.create(A.prototype); globalThis.f = () => new A(2);",
        "function F() {} globalThis.keep = Object.create(F.prototype); globalThis.f = () => Reflect.construct(Array, [1, 2], F);",
    };
    long thrown = 0, ran = 0, bad = 0, refused = 0;
    size_t k;
    int shrink, pools;
    for (pools = 0; pools < 2; pools++) {
        setenv("DYNAJS_MALLOC_POOLS", pools ? "on" : "off", 1);
        for (k = 0; k < sizeof progs / sizeof progs[0]; k++) {
            for (shrink = 0; shrink < 2; shrink++) {
                long n;
                for (n = 1; n < 200; n++) {
                    long live = oomrt_live;
                    JSRuntime* rt = oomrt_new();
                    JSContext* ctx = JS_NewContext(rt);
                    JSValue f, v;
                    size_t before;
                    JS_FreeValue(ctx, run(ctx, progs[k], JS_EVAL_TYPE_GLOBAL));
                    f = get(ctx, "f");
                    before = oomrt_refused;
                    oomrt_refuse_shrink = shrink;
                    oomrt_fail_at = n;
                    v = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
                    oomrt_fail_at = 0;
                    oomrt_refuse_shrink = 0;
                    if (JS_IsException(v)) {
                        JSValue e = JS_GetException(ctx);
                        thrown++;
                        bad += !JS_IsError(ctx, e);
                        JS_FreeValue(ctx, e);
                    } else {
                        ran++;
                        bad += JS_IsArray(ctx, v) != 1 || JS_HasException(ctx);
                    }
                    JS_FreeValue(ctx, v);
                    JS_FreeValue(ctx, f);
                    JS_RunGC(rt);
                    JS_FreeContext(ctx);
                    JS_FreeRuntime(rt);
                    bad += oomrt_live != live;
                    if (oomrt_refused == before)
                        break;
                    refused++;
                }
                check(n < 200, "array-ctor", "the sweep ends");
            }
        }
    }
    unsetenv("DYNAJS_MALLOC_POOLS");
    printf("array-ctor: %ld refused, %ld threw, %ld returned, %ld bad\n", refused, thrown, ran, bad);
    check(thrown > 0 && ran > 0, "array-ctor", "the sweep crosses the failure boundary");
    check(bad == 0, "array-ctor", "a refused Array construction throws an Error or returns an array, and frees everything");
}

typedef struct {
    const char* tag;
    const char* call;
    const char* fulfilled;
} comb_prog;

#define COMB_KEYS "{ zqa: ps[0], 7654321: ps[1], zqb: ps[2], 7654322: ps[3] }"
#define COMB_ONE "(e, i) => e.status === 'fulfilled' ? e.value === i : e.status === 'rejected' && (e.reason === i || e.reason instanceof Error)"

static const comb_prog comb_progs[] = {
    { "all", "Promise.all(ps)", "v.length === 4 && v.join() === '0,1,2,3'" },
    { "subclass-all", "P.all(ps)", "v.length === 4 && v.join() === '0,1,2,3'" },
    { "allSettled", "Promise.allSettled(ps)", "v.length === 4 && v.every(" COMB_ONE ")" },
    { "any", "Promise.any(ps)", "v >= 0 && v <= 3" },
    { "race", "Promise.race(ps)", "v >= 0 && v <= 3" },
    { "allKeyed", "Promise.allKeyed(" COMB_KEYS ")",
        "Object.keys(v).join() === '7654321,7654322,zqa,zqb' && Object.values(v).join() === '1,3,0,2'" },
    { "allSettledKeyed", "Promise.allSettledKeyed(" COMB_KEYS ")",
        "Object.keys(v).join() === '7654321,7654322,zqa,zqb' && Object.values(v).every((e, k) => (" COMB_ONE ")(e, [1, 3, 0, 2][k]))" },
};

static int comb_run(const comb_prog* p, int mode, long n, int* refused, const char** why)
{
    long live = oomrt_live;
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = JS_NewContext(rt);
    char src[1024];
    JSValue v, agg;
    size_t before = oomrt_refused;
    long left = 0;
    int ok = 1;
    snprintf(src, sizeof src,
        "class P extends Promise {} globalThis.mode = %d; globalThis.res = []; globalThis.keep = Object.create(AggregateError.prototype);"
        "globalThis.ps = [0, 1, 2].map((i) => new Promise((r, j) => res.push(mode === 1 || (mode === 2 && i === 1) ? j : r)));"
        "ps.push({ then(r, j) { (mode === 1 ? j : r)(3); } });", mode);
    JS_FreeValue(ctx, run(ctx, src, JS_EVAL_TYPE_GLOBAL));
    snprintf(src, sizeof src, "globalThis.agg = %s;", p->call);
    if (n > 0)
        oomrt_fail_at = n;
    v = run(ctx, src, JS_EVAL_TYPE_GLOBAL);
    left = oomrt_fail_at;
    if (!JS_IsException(v) && JS_HasException(ctx)) {
        ok = 0;
        *why = "stale exception after the call";
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    oomrt_fail_at = 0;
    if (JS_IsException(v))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, run(ctx, "res.forEach((f, i) => f(i));", JS_EVAL_TYPE_GLOBAL));
    if (n > 0)
        oomrt_fail_at = left;
    else
        oomrt_cap = 0;
    drain(rt);
    oomrt_fail_at = 0;
    oomrt_cap = (size_t)-1;
    *refused = oomrt_refused != before;
    agg = get(ctx, "agg");
    if (!JS_IsUndefined(agg)) {
        if (JS_PromiseState(ctx, agg) == JS_PROMISE_PENDING) {
            ok = 0;
            *why = "pending";
        }
        if (ok) {
            static char msg[256];
            const char* s;
            snprintf(src, sizeof src,
                "globalThis.bad = 'no reaction'; agg.then((v) => { bad = (%s) ? '' : 'fulfilled ' + JSON.stringify(v); },"
                "(e) => { const fine = e instanceof AggregateError ? !!e.errors && e.errors.length === 4 : e instanceof Error || (e >= 0 && e <= 3);"
                " bad = fine ? '' : 'rejected ' + String(e) + ' ' + Object.keys(Object(e)); });",
                p->fulfilled);
            JS_FreeValue(ctx, run(ctx, src, JS_EVAL_TYPE_GLOBAL));
            drain(rt);
            v = get(ctx, "bad");
            s = JS_ToCString(ctx, v);
            if (!s || *s) {
                ok = 0;
                snprintf(msg, sizeof msg, "wrong settlement: %s", s ? s : "?");
                *why = msg;
            }
            JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, v);
        }
    }
    JS_FreeValue(ctx, agg);
    if (JS_HasException(ctx)) {
        ok = 0;
        *why = "stale exception";
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    if (oomrt_live != live) {
        ok = 0;
        *why = "leaked allocations";
    }
    return ok;
}

static void case_combinator_settle(void)
{
    size_t k;
    int mode, pools;
    for (pools = 0; pools < 2; pools++) {
        setenv("DYNAJS_MALLOC_POOLS", pools ? "on" : "off", 1);
        for (k = 0; k < sizeof comb_progs / sizeof comb_progs[0]; k++) {
            const comb_prog* p = &comb_progs[k];
            for (mode = 0; mode < 3; mode++) {
                long n, bad = 0, first = 0;
                int refused = 0;
                const char* why = "";
                const char* first_why = "";
                if (!pools) {
                    int ok = comb_run(p, mode, 0, &refused, &why);
                    if (!ok)
                        printf("FAIL: combinator-settle: %s mode %d: every job allocation refused: %s\n", p->tag, mode, why);
                    check(ok, "combinator-settle", "total refusal during the jobs still settles the aggregate");
                }
                for (n = 1; n < 4000; n++) {
                    if (!comb_run(p, mode, n, &refused, &why)) {
                        if (!bad++) {
                            first = n;
                            first_why = why;
                        }
                    }
                    if (!refused)
                        break;
                }
                if (bad)
                    printf("FAIL: combinator-settle: %s mode %d pools %d: %ld bad runs, first at %ld: %s\n", p->tag, mode, pools, bad, first, first_why);
                check(bad == 0 && n < 4000, "combinator-settle", "any single refused allocation settles the aggregate correctly");
            }
        }
    }
    unsetenv("DYNAJS_MALLOC_POOLS");
}

static void case_combinator_throwing_resolve(void)
{
    static const char src[] = "globalThis.log = [];"
                              "for (const name of ['all', 'allSettled']) {"
                              "  let element; const C = function (ex) { ex(() => { throw new Error('zq'); }, () => { log.push('rejected'); }); };"
                              "  C.resolve = (x) => ({ then(f) { element = f; } });"
                              "  Promise[name].call(C, [1]);"
                              "  try { element(1); log.push('returned'); } catch (e) { log.push(e.message); }"
                              "}"
                              "globalThis.out = log.join();";
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = JS_NewContext(rt);
    JSValue v = run(ctx, src, JS_EVAL_TYPE_GLOBAL);
    const char* s;
    JS_FreeValue(ctx, v);
    v = get(ctx, "out");
    s = JS_ToCString(ctx, v);
    if (!s)
        JS_FreeValue(ctx, JS_GetException(ctx));
    check(s && !strcmp(s, "zq,zq"), "combinator-throwing-resolve", "an error thrown by the caller's resolve propagates and rejects nothing");
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static void case_atom(void)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = JS_NewContext(rt);
    JSValue obj = JS_NewObject(ctx);
    long refused = 0, silent = 0, stale = 0;
    int api, i;
    for (api = 0; api < 4; api++) {
        for (i = 0; i < 40000; i++) {
            char name[32];
            size_t before = oomrt_refused;
            int failed = 0;
            snprintf(name, sizeof(name), "atom_%d_%d", api, i);
            oomrt_fail_at = 2;
            if (api == 0 || api == 1) {
                JSAtom a = api == 0 ? JS_NewAtom(ctx, name) : JS_NewAtomUInt32(ctx, 0x80000000u + (uint32_t)i);
                oomrt_fail_at = 0;
                failed = a == JS_ATOM_NULL;
                if (!failed && api == 1 && i % 2)
                    JS_FreeAtom(ctx, a);
            } else if (api == 2) {
                JSValue v = JS_GetPropertyStr(ctx, obj, name);
                oomrt_fail_at = 0;
                failed = JS_IsException(v);
                JS_FreeValue(ctx, v);
            } else {
                int r = JS_SetPropertyStr(ctx, obj, name, JS_NewInt32(ctx, i));
                oomrt_fail_at = 0;
                failed = r < 0;
            }
            refused += oomrt_refused != before;
            if (failed && !JS_HasException(ctx))
                silent++;
            if (!failed && JS_HasException(ctx))
                stale++;
            if (JS_HasException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
    }
    check(refused > 0, "atom", "no allocation was refused");
    check(silent == 0, "atom", "an atom creation failed with nothing thrown");
    check(stale == 0, "atom", "a success left an exception pending");
    JS_FreeValue(ctx, obj);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static JSValue reaction_nop(JSContext* ctx, JSValueConst data, int magic, int is_reject, JSValueConst arg)
{
    (void)ctx;
    (void)data;
    (void)magic;
    (void)is_reject;
    (void)arg;
    return JS_UNDEFINED;
}

static void case_reaction(void)
{
    long n, silent = 0, failed = 0;
    for (n = 1; n < 64; n++) {
        JSRuntime* rt = oomrt_new();
        JSContext* ctx = JS_NewContext(rt);
        JSValue v;
        size_t before = oomrt_refused;
        oomrt_fail_at = n;
        v = JS_NewPromiseReaction(ctx, reaction_nop, JS_UNDEFINED, 0);
        oomrt_fail_at = 0;
        if (JS_IsException(v)) {
            failed++;
            if (!JS_HasException(ctx))
                silent++;
            else
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
        JS_FreeValue(ctx, v);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
        if (oomrt_refused == before)
            break;
    }
    check(failed > 0, "reaction", "no refused allocation failed the call");
    check(silent == 0, "reaction", "JS_NewPromiseReaction failed with nothing thrown");
}

static void case_error_ctor(void)
{
    static const char src[] = "globalThis.errs = [function né_ctor() { return new Error('x'.repeat(40), { cause: 1 }); },"
                              " function né_agg() { return new AggregateError([1, 2, 3], 'y'.repeat(40), { cause: 2 }); },"
                              " function né_sup() { return new SuppressedError(1, 2, 'z'.repeat(40)); },"
                              " function né_native() { try { (1).toFixed(200); } catch (e) { return e; } },"
                              " function né_interp() { try { null.zq; } catch (e) { return e; } }];";
    long n, left = 0, thrown = 0, ran = 0, broken = 0;
    int which;
    for (which = 0; which < 5; which++) {
        for (n = 1; n < 400; n++) {
            JSRuntime* rt = oomrt_new();
            JSContext* ctx = JS_NewContext(rt);
            JSValue list, f, v;
            size_t before;
            JS_FreeValue(ctx, run(ctx, src, JS_EVAL_TYPE_GLOBAL));
            list = get(ctx, "errs");
            f = JS_GetPropertyUint32(ctx, list, (uint32_t)which);
            before = oomrt_refused;
            oomrt_fail_at = n;
            v = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
            oomrt_fail_at = 0;
            if (JS_IsException(v)) {
                thrown++;
                JS_FreeValue(ctx, JS_GetException(ctx));
            } else {
                JSValue st;
                ran++;
                if (JS_HasException(ctx)) {
                    left++;
                    JS_FreeValue(ctx, JS_GetException(ctx));
                }
                st = JS_GetPropertyStr(ctx, v, "stack");
                if (JS_IsException(st))
                    broken++;
                JS_FreeValue(ctx, st);
            }
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, f);
            JS_FreeValue(ctx, list);
            JS_FreeContext(ctx);
            JS_FreeRuntime(rt);
            if (oomrt_refused == before)
                break;
        }
    }
    printf("error-ctor: %ld threw, %ld returned, %ld returned with an exception pending, %ld unreadable stacks\n", thrown, ran, left, broken);
    check(thrown > 0 && ran > 0, "error-ctor", "the sweep crosses the failure boundary");
    check(left == 0, "error-ctor", "an error constructor never returns an object with an exception pending");
    check(broken == 0, "error-ctor", "the stack of a returned error is readable");
}

static void case_literal(void)
{
    enum { N = 2500 };
    long bad = 0, refused = 0;
    size_t slots = 711;
    int shape, k, i;
    for (k = 0; k < 12; k++, slots = slots * 3 / 2) {
        for (shape = 0; shape < 2; shape++) {
            JSRuntime* rt = oomrt_new();
            JSContext* ctx = JS_NewContext(rt);
            static JSValue keep[N];
            size_t before = oomrt_refused;
            int n = 0;
            for (i = 0; i < N && oomrt_refused == before; i++) {
                char src[96];
                JSValue v;
                snprintf(src, sizeof(src), shape ? "var o = { k: 'zqv_%d_%d' };" : "var s = 'zqs_%d_%d';", k, i);
                oomrt_size_lo = slots * sizeof(void*);
                oomrt_size_nth = 1;
                v = run(ctx, src, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
                oomrt_size_nth = 0;
                if (JS_IsException(v)) {
                    JS_FreeValue(ctx, JS_GetException(ctx));
                } else if (JS_HasException(ctx)) {
                    bad++;
                    JS_FreeValue(ctx, JS_GetException(ctx));
                }
                keep[n++] = v;
            }
            refused += oomrt_refused != before;
            for (i = 0; i < n; i++)
                JS_FreeValue(ctx, keep[i]);
            JS_FreeContext(ctx);
            JS_FreeRuntime(rt);
        }
    }
    printf("literal: %ld refused table growths, %ld succeeded with an exception pending\n", refused, bad);
    check(bad == 0 && refused > 0, "literal", "a compile that succeeds leaves no exception pending");
}

static void case_length(void)
{
    long bad = 0, refused = 0;
    int i;
    for (i = 1; i < 12; i++) {
        JSRuntime* rt = oomrt_new();
        JSContext* ctx = JS_NewContext(rt);
        JSValue f, v;
        size_t before;
        JS_FreeValue(ctx, run(ctx, "globalThis.a = []; a[3000000000] = 1; globalThis.f = () => { a.length = 3000000000; };", JS_EVAL_TYPE_GLOBAL));
        f = get(ctx, "f");
        before = oomrt_refused;
        oomrt_fail_at = i;
        v = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
        oomrt_fail_at = 0;
        refused += oomrt_refused != before;
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
        } else if (JS_HasException(ctx)) {
            bad++;
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, f);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
    printf("length: %ld refused shrinks, %ld succeeded with an exception pending\n", refused, bad);
    check(bad == 0 && refused > 0, "length", "a shrink that succeeds leaves no exception pending");
}

static void case_filename(void)
{
    long i, refused = 0, stacks = 0;
    for (i = 1; i < 80; i++) {
        JSRuntime* rt = oomrt_new();
        JSContext* ctx = JS_NewContext(rt);
        char file[48];
        size_t before = oomrt_refused;
        const char* src = "(() => { null.x })()";
        JSValue v;
        snprintf(file, sizeof(file), "zq_file_%ld.js", i);
        oomrt_fail_at = i;
        v = JS_Eval(ctx, src, strlen(src), file, JS_EVAL_TYPE_GLOBAL);
        oomrt_fail_at = 0;
        refused += oomrt_refused != before;
        if (JS_IsException(v)) {
            JSValue e = JS_GetException(ctx);
            JSValue st = JS_IsObject(e) ? JS_GetPropertyStr(ctx, e, "stack") : JS_UNDEFINED;
            stacks += JS_IsString(st);
            JS_FreeValue(ctx, st);
            JS_FreeValue(ctx, e);
        }
        JS_FreeValue(ctx, v);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
    printf("filename: %ld refused evals, %ld stacks built\n", refused, stacks);
    check(refused > 0 && stacks > 0, "filename", "a refused allocation leaves the backtrace readable");
}

#define COMPILE_EDGES 13

typedef struct {
    const char* tag;
    const char* setup;
    const char* src;
    int module;
} compile_prog;

static const compile_prog compile_progs[] = {
    { "switch-frozen", NULL,
        "(function(){ const T = Object.freeze({zqa:1, zqb:2, zqc:3, zqd:4, zqe:5, zqf:'zqs'});"
        " function f(x){ switch(x){ case T.zqa: return 'a'; case T.zqb: return 'b'; case T.zqc: return 'c';"
        " case T.zqd: return 'd'; case T.zqe: return 'e'; default: return 'z'; } }"
        " return f(1)+f(5)+f(9)+T.zqa+T['zqb']+T.zqf; })()",
        0 },
    { "switch-patched-freeze", "Object.freeze = function (o) { o.zqa = 100; return o; };",
        "(function(){ const T = Object.freeze({zqa:1, zqb:2, zqc:3, zqd:4, zqe:5, zqf:'zqs'});"
        " function f(x){ switch(x){ case T.zqa: return 'a'; case T.zqb: return 'b'; case T.zqc: return 'c';"
        " case T.zqd: return 'd'; case T.zqe: return 'e'; default: return 'z'; } }"
        " return f(1)+f(100)+f(2)+T.zqa+T.zqf; })()",
        0 },
    { "frozen-many", NULL,
        "(function(){ const T = Object.freeze({zk00:'zv00',zk01:'zv01',zk02:'zv02',zk03:'zv03',zk04:'zv04',zk05:'zv05',zk06:'zv06',"
        "zk07:'zv07',zk08:'zv08',zk09:'zv09',zk10:'zv10',zk11:'zv11',zk12:'zv12',zk13:'zv13',zk14:'zv14',zk15:'zv15',zk16:true,zk17:false,"
        "zk18:null,zk19:19}); function g(){ return T.zk00+T.zk07+T.zk15+T.zk16+T.zk17+T.zk18+T.zk19; } return g()+T.zk01+(()=>T.zk14)(); })()",
        0 },
    { "frozen-dup", NULL,
        "(function(){ const T = Object.freeze({zlead:'x',za:'oa',za:'na',zb:'ob',zb:'nb',zc:'oc',zc:'nc',zd:'od',zd:'"
        "nd',ze:'oe',ze:'ne',zf:'of',zf:'nf',zg:'og',zg:'ng',zh:'oh',zh:'nh',zi:'oi',zi:'ni',zj:'oj"
        "',zj:'nj',}); return T.za+T.zb+T.zc+T.zd+T.ze+T.zf+T.zg+T.zh+T.zi+T.zj; })()",
        0 },
    { "closures", NULL,
        "(function(){ var zqa = 1, zqb = 2; function zqf(zqc, ...zqr){ let zqd = zqc; return () => { zqa++; return zqa + zqb + zqd + zqr.length + arguments.length; }; }"
        " var zqs = 'a-long-literal-zqlit-0123456789-0123456789-0123456789'; var zqo = { '17': 1, '99999': 2, 'k z': 3, [zqs]: 4, zqm() { return this['17']; } };"
        " return '' + zqf(1,2,3)() + zqo.zqm() + zqo['k z'] + zqo[zqs] + `t${zqs}u` + /zq(a+)b/.exec('zqaab')[1]; })()",
        0 },
    { "classes", NULL,
        "(function(){ class ZqA { #zqx = 1; static #zqy = 2; zqf = 'zqfield'; get zqg() { return this.#zqx; } set zqg(v) { this.#zqx = v; }"
        " static zqs() { return ZqA.#zqy; } zqm() { return 'A'; } static { this.zqz = 3; } }"
        " class ZqB extends ZqA { zqm() { return 'B' + super.zqm(); } constructor() { super(); this.zqn = new.target.name; }"
        " static zqh(o) { return 'k' in o; } }"
        " var b = new ZqB(); b.zqg = 7; return b.zqm() + b.zqg + ZqA.zqs() + ZqA.zqz + b.zqf + b.zqn + ZqB.zqh({k: 1}); })()",
        0 },
    { "destructure", NULL,
        "(function(){ var {zqa, zqb: {zqc = 'zqdef'} = {}, ...zqrest} = {zqa: 1, zqd: 2}; var [zqe, , zqf = 3, ...zqg] = [1, 2, undefined, 4, 5];"
        " function h({zqh = zqa} = {}, zqi = () => zqh) { return zqi(); }"
        " var zqj = null; return '' + zqa + zqc + zqrest.zqd + zqe + zqf + zqg.join() + h() + (zqj?.zqk?.zql ?? 'zqnone') + Math.max(...zqg); })()",
        0 },
    { "flow", NULL,
        "(function(){ var zqo = '', zqp = {zqq: 1}; zqouter: for (const zqk in zqp) { for (let zqi = 0; zqi < 3; zqi++) { if (zqi == 2) break zqouter; zqo += zqk + zqi; } }"
        " try { try { throw new Error('zqboom'); } finally { zqo += 'F'; } } catch ({message: zqm}) { zqo += zqm; }"
        " with (zqp) { zqo += zqq; } { using zqu = { [Symbol.dispose]() { zqo += 'D'; } }; }"
        " function* zqgen() { yield 1; yield* [2, 3]; } for (const zqv of zqgen()) zqo += zqv;"
        " async function zqas() { await null; for await (const zqw of [1]) {} } zqas(); return zqo; })()",
        0 },
    { "eval-annexb", NULL,
        "(function(){ var zqr = ''; (function(){ { function arguments() {} } zqr += typeof arguments; })();"
        " (function(){ eval('var arguments = 1'); zqr += arguments; })();"
        " (function(){ eval('function arguments(){}'); zqr += typeof arguments; })();"
        " (function(zqa){ { function zqblk() { return zqa; } } zqr += zqblk() + eval('var zqv = zqa; zqv') + eval('{ function zqe(){} } typeof zqe'); })(5);"
        " (0, eval)('var zqglobal_i = 3'); return zqr + zqglobal_i; })()",
        0 },
    { "top-level", NULL,
        "var zqtv = 1; let zqtl = 'zqtlv'; const zqtc = Object.freeze({zqm: 'zqmv'}); function zqtf() { return zqtc.zqm + zqtl + zqtv; }"
        " class ZqTop {} zqtf() + typeof ZqTop + zqtc['zqm']",
        0 },
    { "module", NULL,
        "export const zqx = Object.freeze({zqa: 'zqav'}); export default function () { return zqx.zqa; }"
        " export class ZqC { zqm() {} } let zqy = 2; export { zqy as zqz };",
        1 },
};

#define EDGE_PAIR "+T.zqa+T.zqb"
#define EDGE_TEN EDGE_PAIR EDGE_PAIR EDGE_PAIR EDGE_PAIR EDGE_PAIR
#define EDGE_SUM EDGE_TEN EDGE_TEN EDGE_TEN EDGE_TEN EDGE_TEN EDGE_TEN EDGE_TEN EDGE_TEN EDGE_TEN

static void compile_edge_src(char* out, size_t cap, int pad)
{
    snprintf(out, cap,
        "(function(){ const T = Object.freeze({zqa:1, zqb:2}); function g(q) { %.*sq; return 0" EDGE_SUM
        "; } return '' + g(1); })()",
        pad, "!!!!!!!!!!!!!!!!");
}

static int compile_atoms(JSRuntime* rt, int64_t* mallocs)
{
    JSMemoryUsage mu;
    JS_RunGC(rt);
    JS_ComputeMemoryUsage(rt, &mu);
    *mallocs = mu.malloc_count;
    return (int)mu.atom_count;
}

static int compile_once(JSRuntime* rt, const compile_prog* p, long n, char* out, size_t cap, int* refused, int* stale)
{
    JSContext* ctx = JS_NewContext(rt);
    JSValue v;
    size_t before;
    int ok = 0, flags = (p->module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL) | JS_EVAL_FLAG_COMPILE_ONLY;
    out[0] = 0;
    if (p->setup)
        JS_FreeValue(ctx, run(ctx, p->setup, JS_EVAL_TYPE_GLOBAL));
    before = oomrt_refused;
    oomrt_fail_at = n;
    v = run(ctx, p->src, flags);
    oomrt_fail_at = 0;
    *refused = oomrt_refused != before;
    *stale = 0;
    if (JS_IsException(v)) {
        *stale = !JS_HasException(ctx);
        if (!*stale) {
            JSValue e = JS_GetException(ctx);
            const char* s = JS_ToCString(ctx, e);
            if (s && strncmp(s, "SyntaxError", 11) == 0)
                snprintf(out, cap, "%s", s);
            if (s)
                JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, e);
            if (JS_HasException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
    } else {
        ok = 1;
        *stale = JS_HasException(ctx);
        if (p->module) {
            snprintf(out, cap, "module");
        } else {
            JSValue r = JS_EvalFunction(ctx, v);
            const char* s;
            drain(rt);
            s = JS_IsException(r) ? NULL : JS_ToCString(ctx, r);
            snprintf(out, cap, "%s", s ? s : "<threw>");
            if (s)
                JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, r);
            v = JS_UNDEFINED;
        }
    }
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    return ok;
}

static void case_compile(void)
{
    size_t k;
    const char* only = getenv("OOM_PROG");
    setenv("DYNAJS_MALLOC_POOLS", "off", 1);
    for (k = 0; k < sizeof compile_progs / sizeof compile_progs[0] + COMPILE_EDGES; k++) {
        static char edge_src[2048];
        static compile_prog edge = { "edge", NULL, edge_src, 0 };
        const compile_prog* p = &edge;
        if (k < sizeof compile_progs / sizeof compile_progs[0])
            p = &compile_progs[k];
        else
            compile_edge_src(edge_src, sizeof(edge_src), (int)(k - sizeof compile_progs / sizeof compile_progs[0]));
        JSRuntime* rt;
        char want[512], got[512];
        int64_t m0, m1;
        long n, atom_leaks = 0, mem_leaks = 0, drift = 0, silent = 0, swept = 0, failed = 0;
        long first_atom = 0, first_mem = 0, first_drift = 0, first_silent = 0, syntax = 0;
        int a0, a1, refused, stale, ok;
        if (only && strcmp(only, p->tag))
            continue;
        rt = oomrt_new();
        ok = compile_once(rt, p, 0, want, sizeof(want), &refused, &stale);
        check(ok && strcmp(want, "<threw>") != 0, p->tag, "the program compiles and runs without refusal");
        compile_once(rt, p, 0, got, sizeof(got), &refused, &stale);
        a0 = compile_atoms(rt, &m0);
        for (n = 1; n < 200000; n++) {
            ok = compile_once(rt, p, n, got, sizeof(got), &refused, &stale);
            if (!refused)
                break;
            swept++;
            failed += !ok;
            if (!ok && got[0] && !syntax++)
                printf("compile %s: n=%ld refused allocation reported as '%s'\n", p->tag, n, got);
            if (stale && !silent++)
                first_silent = n;
            if (ok && strcmp(got, want) != 0 && !drift++) {
                first_drift = n;
                printf("compile %s: n=%ld got '%s' want '%s'\n", p->tag, n, got, want);
            }
            a1 = compile_atoms(rt, &m1);
            if (a1 != a0 && !atom_leaks++)
                first_atom = n;
            if (m1 != m0 && !mem_leaks++)
                first_mem = n;
            a0 = a1;
            m0 = m1;
        }
        printf("compile %s: %ld refusals, %ld failed, drift %ld@%ld, silent %ld@%ld, atom-count %ld@%ld, malloc-count %ld@%ld\n",
            p->tag, swept, failed, drift, first_drift, silent, first_silent, atom_leaks, first_atom, mem_leaks, first_mem);
        check(swept > 20 && failed > 0, p->tag, "the sweep refused the compiler's allocations");
        check(drift == 0, p->tag, "a compile that succeeds under a refused allocation behaves as without it");
        check(silent == 0, p->tag, "success leaves nothing pending, failure leaves an exception");
        check(syntax == 0, p->tag, "a refused allocation is not reported as a SyntaxError");
        check(atom_leaks == 0, p->tag, "no atom reference is leaked or dropped by a refused compile");
        check(mem_leaks == 0, p->tag, "a refused compile leaves no allocation behind");
        JS_FreeRuntime(rt);
    }
    unsetenv("DYNAJS_MALLOC_POOLS");
}

static const char* const eval_progs[] = {
    "(function zqname(){ var r = eval('var zqname = 1; var zqa = zqname + 1; function zqg(){ return zqname + arguments.length } zqg(1, 2)');"
    " return '' + r + zqname + zqa + (() => zqname)() + delete zqname + typeof zqname; })",
    "(function zqp(zqx = 1){ eval('var arguments; var zqq = typeof arguments'); var zqr = eval('var arguments = [zqx, 2]; arguments.join()');"
    " return zqq + zqr + arguments.length; })",
    "(function(zqx){ return eval('class ZqC { #zqy = 1; m() { return this.#zqy } } let [zqa, ...zqb] = [1, 2, 3];"
    " (() => zqa + zqb.join() + new ZqC().m() + /zq(a+)/.exec(\"zqaa\")[1] + `t${zqa}` + arguments.length)()'); })",
    "(function(){ var zqs = ''; with ({ zqw: 1 }) { eval('eval(\"var zqz = zqw + 1\"); zqs += zqz'); }"
    " for (let zqi = 0; zqi < 2; zqi++) zqs += eval('let zql = zqi; (function zqh(){ eval(\"var zqh = 7\"); return zqh + zql })()'); return zqs + zqz; })",
    "(function zqk(zqa = eval('var zqd = 2; () => zqd + typeof zqk'), zqb = zqa()){ return eval('\"use strict\"; var zqe = zqb; zqe') + zqb; })",
    "(function(){ function* zqg(){ eval('var zqv = 3'); yield zqv; yield eval('({ zqm() { return zqv }, [\"zq\" + zqv]: 1 }).zqm()'); }"
    " var zqo = ''; for (const zqe of zqg()) zqo += zqe; zqo += eval('async () => { await 0 }; typeof zqo'); return zqo; })",
};

static void case_direct_eval(void)
{
    size_t k;
    setenv("DYNAJS_MALLOC_POOLS", "off", 1);
    for (k = 0; k < sizeof eval_progs / sizeof eval_progs[0]; k++) {
        JSRuntime* rt = oomrt_new();
        char want[256] = "", got[256], tag[16];
        int64_t m0 = 0, m1;
        long n, swept = 0, failed = 0, drift = 0, silent = 0, wrong = 0, atom_leaks = 0, mem_leaks = 0;
        int a0 = 0, a1;
        snprintf(tag, sizeof(tag), "eval-%d", (int)k);
        for (n = -1; n < 200000; n++) {
            JSContext* ctx = JS_NewContext(rt);
            JSValue f = run(ctx, eval_progs[k], JS_EVAL_TYPE_GLOBAL), v;
            size_t before = oomrt_refused;
            int refused, ok;
            oomrt_fail_at = n > 0 ? n : 0;
            v = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
            oomrt_fail_at = 0;
            refused = oomrt_refused != before;
            ok = !JS_IsException(v);
            got[0] = 0;
            if (ok && JS_HasException(ctx))
                silent++;
            if (!ok && !JS_HasException(ctx))
                silent++;
            if (!ok) {
                JS_FreeValue(ctx, v);
                v = JS_GetException(ctx);
            }
            {
                const char* s = JS_ToCString(ctx, v);
                if (s) {
                    snprintf(got, sizeof(got), "%s", s);
                    JS_FreeCString(ctx, s);
                } else {
                    JS_FreeValue(ctx, JS_GetException(ctx));
                }
            }
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, f);
            drain(rt);
            JS_FreeContext(ctx);
            if (n <= 0) {
                if (n < 0)
                    snprintf(want, sizeof(want), "%s", got);
                check(ok && !strcmp(got, want), tag, "the program runs the same without refusal");
                a0 = compile_atoms(rt, &m0);
                continue;
            }
            if (!refused)
                break;
            swept++;
            failed += !ok;
            if (ok && strcmp(got, want) && !drift++)
                printf("%s: n=%ld got '%s' want '%s'\n", tag, n, got, want);
            if (!ok && strncmp(got, "InternalError", 13) && got[0] && strcmp(got, "null") && !wrong++)
                printf("%s: n=%ld refused allocation reported as '%s'\n", tag, n, got);
            a1 = compile_atoms(rt, &m1);
            if (a1 != a0 && !atom_leaks++)
                printf("%s: n=%ld atoms %d -> %d\n", tag, n, a0, a1);
            if (m1 != m0 && !mem_leaks++)
                printf("%s: n=%ld mallocs %lld -> %lld\n", tag, n, (long long)m0, (long long)m1);
            a0 = a1;
            m0 = m1;
        }
        printf("%s: '%s' %ld refusals, %ld failed, drift %ld, silent %ld, wrong %ld, atom drift %ld, malloc drift %ld\n",
            tag, want, swept, failed, drift, silent, wrong, atom_leaks, mem_leaks);
        check(swept > 50 && failed > 0, tag, "the sweep refused the eval's allocations");
        check(drift == 0, tag, "an eval that succeeds under a refused allocation gives the same result");
        check(silent == 0, tag, "success leaves nothing pending, failure leaves an exception");
        check(wrong == 0, tag, "a refused allocation is reported as InternalError");
        check(atom_leaks == 0, tag, "no atom reference is leaked or dropped");
        check(mem_leaks == 0, tag, "no allocation is left behind");
        JS_FreeRuntime(rt);
    }
    unsetenv("DYNAJS_MALLOC_POOLS");
}

static int settle_alternate;
static unsigned long settle_tick;

static void* settle_malloc(JSMallocState* s, size_t n)
{
    if (settle_alternate && (settle_tick++ & 1)) {
        oomrt_refused++;
        return NULL;
    }
    return oomrt_malloc(s, n);
}

static const JSMallocFunctions settle_mf = { settle_malloc, oomrt_free, oomrt_realloc, oomrt_usable };

enum { SETTLE_CLEAN, SETTLE_REFUSE_ALL, SETTLE_REFUSE_ODD };

static char* settle_run(int n, int reject, int fault, int drain_it, size_t* refused, int* threw)
{
    JSRuntime* rt = JS_NewRuntime2(&settle_mf, NULL);
    JSContext* ctx = JS_NewContext(rt);
    char src[640];
    char* out = NULL;
    JSValue fn, v, arg;
    size_t before;
    snprintf(src, sizeof(src),
        "globalThis.log = [];"
        "globalThis.p = new Promise((a, b) => { globalThis.ok = a; globalThis.no = b; });"
        "Promise.resolve().then(() => log.push(-2));"
        "for (let i = 0; i < %d; i++)"
        "  p.then(v => (log.push(i), v), e => (log.push(i), e)).then(() => log.push(%d + 1 + i));"
        "(async () => { try { await p; } catch {} log.push(%d); })();",
        n, n, n);
    JS_FreeValue(ctx, run(ctx, src, JS_EVAL_TYPE_GLOBAL));
    fn = get(ctx, reject ? "no" : "ok");
    arg = JS_NewInt32(ctx, 5);
    before = oomrt_refused;
    oomrt_cap = fault == SETTLE_REFUSE_ALL ? 0 : (size_t)-1;
    settle_alternate = fault == SETTLE_REFUSE_ODD;
    v = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&arg);
    settle_alternate = 0;
    oomrt_cap = (size_t)-1;
    *refused = oomrt_refused - before;
    *threw = JS_IsException(v) || JS_HasException(ctx);
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, fn);
    if (drain_it) {
        const char* s;
        JS_FreeValue(ctx, run(ctx, "Promise.resolve().then(() => log.push(-1));", JS_EVAL_TYPE_GLOBAL));
        JS_RunGC(rt);
        drain(rt);
        v = run(ctx, "log.join()", JS_EVAL_TYPE_GLOBAL);
        s = JS_ToCString(ctx, v);
        if (s) {
            out = strdup(s);
            JS_FreeCString(ctx, s);
        } else {
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
        JS_FreeValue(ctx, v);
    }
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return out;
}

static int settle_thenable(int through_c, size_t cap, int* threw, size_t* refused)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = JS_NewContext(rt);
    JSValue fn, p, t, v;
    size_t before;
    int state;
    JS_FreeValue(ctx, run(ctx, "globalThis.t = { then(r) { r(7); } };", JS_EVAL_TYPE_GLOBAL));
    if (through_c) {
        p = JS_NewPromisePending(ctx);
        fn = JS_UNDEFINED;
    } else {
        JS_FreeValue(ctx, run(ctx, "globalThis.p = new Promise(a => { globalThis.ok = a; });", JS_EVAL_TYPE_GLOBAL));
        p = get(ctx, "p");
        fn = get(ctx, "ok");
    }
    t = get(ctx, "t");
    before = oomrt_refused;
    oomrt_cap = cap;
    if (through_c) {
        *threw = JS_PromiseSettle(ctx, p, t, 0) < 0;
    } else {
        v = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&t);
        *threw = JS_IsException(v);
        JS_FreeValue(ctx, v);
    }
    oomrt_cap = (size_t)-1;
    *refused = oomrt_refused - before;
    *threw |= JS_HasException(ctx);
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    drain(rt);
    state = JS_PromiseState(ctx, p);
    JS_FreeValue(ctx, t);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, p);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return state;
}

static void case_settle(void)
{
    static const int ns[] = { 1, 12, 300, 700 };
    long lost = 0, thrown = 0, refused_all = 0, refused_odd = 0;
    size_t k, refused;
    int reject, fault, threw, c;
    for (k = 0; k < sizeof(ns) / sizeof(ns[0]); k++) {
        for (reject = 0; reject < 2; reject++) {
            char* want = settle_run(ns[k], reject, SETTLE_CLEAN, 1, &refused, &threw);
            for (fault = SETTLE_REFUSE_ALL; fault <= SETTLE_REFUSE_ODD; fault++) {
                char* got = settle_run(ns[k], reject, fault, 1, &refused, &threw);
                thrown += threw;
                if (!want || !got || strcmp(want, got))
                    lost++;
                if (ns[k] >= 300 && fault == SETTLE_REFUSE_ALL)
                    refused_all += refused > 8;
                if (ns[k] >= 300 && fault == SETTLE_REFUSE_ODD)
                    refused_odd += refused > 8;
                free(got);
                settle_run(ns[k], reject, fault, 0, &refused, &threw);
            }
            free(want);
        }
    }
    printf("settle: %ld runs lost or reordered reactions, %ld threw, %ld+%ld runs past the reserve\n", lost, thrown, refused_all, refused_odd);
    check(lost == 0, "settle", "the job order equals the unfaulted run");
    check(thrown == 0, "settle", "settling a promise never throws");
    check(refused_all == 4 && refused_odd == 4, "settle", "the large runs refused more than the reserve holds");
    for (c = 0; c < 2; c++) {
        check(settle_thenable(c, (size_t)-1, &threw, &refused) == JS_PROMISE_FULFILLED && !threw, "settle", "a thenable fulfils with memory");
        check(settle_thenable(c, 0, &threw, &refused) == JS_PROMISE_REJECTED && !threw && refused > 0, "settle", "a thenable whose job is refused rejects");
    }
}

int main(int argc, char** argv)
{
    static const struct { const char* name; void (*fn)(void); } cases[] = {
        { "null", case_null }, { "await", case_await }, { "instanceof", case_instanceof }, { "module", case_module },
        { "module-nth", case_module_nth }, { "bcstring", case_bcstring }, { "longmsg", case_longmsg }, { "combinator-nth", case_combinator_nth },
        { "array-ctor", case_array_ctor }, { "combinator-settle", case_combinator_settle },
        { "combinator-throwing-resolve", case_combinator_throwing_resolve }, { "atom", case_atom }, { "reaction", case_reaction }, { "settle", case_settle }, { "direct-eval", case_direct_eval }, { "literal", case_literal }, { "length", case_length }, { "filename", case_filename },
        { "compile", case_compile },
        { "error-ctor", case_error_ctor },
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++)
        if (argc < 2 || strstr(cases[i].name, argv[1]))
            cases[i].fn();
    printf("test_oom_error_object: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
