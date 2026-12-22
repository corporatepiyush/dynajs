// covers: c:src/modules/scrape/scrape-crawler.c c:src/modules/dkim/dkim-module.c c:src/builtins/disposable.inc.c c:src/serialize/bc_read.inc.c -- a one-shot interrupt raised in user code these natives call must end the run
// Same rules as test_stream_interrupt_api.c: the handler fires once, on the first poll after arm(); a site that consumes the
// uncatchable "interrupted" error lets the script run on, which sets globalThis.leak (a catch handler, a resolved result, or
// the 50 ms timer spin() arms). The loop is then drained, as an embedder that keeps its runtime would: no handler may be
// handed the interrupt as a value. The CLI handler re-fires and so cannot see either.
// Usage: test_interrupt_sites_api [CASE-SUBSTRING].
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int armed, fired;
static int fails, checks;

static int handler(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (armed && !fired) {
        fired = 1;
        return 1;
    }
    return 0;
}

static JSValue h_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    armed = 1;
    return JS_UNDEFINED;
}

static JSContext* new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (!ctx)
        return NULL;
    js_nat_init_all(ctx);
    return ctx;
}

static void check(int ok, const char* name, const char* what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("  FAIL: [%s] %s\n", name, what);
    }
}

#define PRE                                                                                     \
    "const spin = () => { setTimeout(() => { if (globalThis.leak === undefined) globalThis.leak = \"timer\"; }, 50); arm(); for (;;) {} };\n" \
    "const leak = (e) => { globalThis.leak = String(e); };\n"

#define CRAWL(get) "const S = await import(\"dyna:scrape\");\nconst cr = new S.Crawl({ get: " get " });\ncr.start(\"http://a.test/\");\ncr.next().then(leak, leak);\n"

#define DKIM(lookup)                                                                                                    \
    "const K = await import(\"dyna:dkim\");\n"                                                                          \
    "const m = \"DKIM-Signature: v=1; a=rsa-sha256; d=example.com; s=sel; h=from; bh=Ck5SoRNWUpSR4X0COv7R5ub2pUTtl6xz4dTFz++ji4M=; b=AAAA\\r\\nFrom: a@example.com\\r\\n\\r\\nbody\\r\\n\";\n" \
    "K.verify(m, { lookup: " lookup " }).then(leak, leak);\n"

static const char* const cases[][2] = {
    { "crawl: reading then of what get() returned", CRAWL("() => ({ get then() { spin(); } })") },
    { "crawl: calling then of what get() returned", CRAWL("() => ({ then() { spin(); } })") },
    { "crawl: reading url of the response", CRAWL("async () => ({ status: 200, headers: {}, body: \"\", get url() { spin(); } })") },
    { "dkim: describing a rejected lookup", DKIM("() => Promise.reject({ toString() { spin(); } })") },
    { "dkim: reading the lookup result", DKIM("() => Promise.resolve(Object.defineProperty([\"x\"], 0, { get() { spin(); } }))") },
    { "async dispose: the constructor of a disposer result",
        "const s = new AsyncDisposableStack();\n"
        "s.defer(() => { const p = Promise.resolve(); Object.defineProperty(p, \"constructor\", { get() { spin(); } }); return p; });\n"
        "s.disposeAsync().then(leak, leak);\n" },
    { "fromAsync: the mapping function", "Array.fromAsync([1], () => { spin(); }).then(leak, leak);\n" },
    { "fromAsync: iterator return() after the mapping function threw",
        "Array.fromAsync({ [Symbol.iterator]() { return { next: () => ({ value: 1, done: false }), return() { spin(); } }; } }, () => { throw 1; }).then(leak, leak);\n" },
};

static void run_case(const char* name, const char* body)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue v, g, l;
    char src[4096];
    int rc;
    armed = 0;
    fired = 0;
    js_std_set_worker_new_context_func(new_ctx);
    js_std_init_handlers(rt);
    ctx = new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    JS_SetInterruptHandler(rt, handler, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "arm", JS_NewCFunction(ctx, h_arm, "arm", 0));
    snprintf(src, sizeof(src), "%s%s", PRE, body);
    v = JS_Eval(ctx, src, strlen(src), "<case>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v) ? -1 : 0;
    if (rc)
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    if (!rc)
        rc = js_std_loop(ctx);
    l = JS_GetPropertyStr(ctx, g, "leak");
    check(fired, name, "the handler fired");
    check(rc != 0, name, "the run ended with the interrupt");
    if (!JS_IsUndefined(l)) {
        const char* s = JS_ToCString(ctx, l);
        char what[256];
        if (!s) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            check(0, name, "user code observed the interrupt");
        } else {
            snprintf(what, sizeof(what), "user code observed the interrupt (leak = %s)", s);
            check(0, name, what);
            JS_FreeCString(ctx, s);
        }
    } else {
        check(1, name, "no leak");
    }
    JS_FreeValue(ctx, l);
    js_std_loop(ctx);
    JS_FreeValue(ctx, JS_GetException(ctx));
    l = JS_GetPropertyStr(ctx, g, "leak");
    {
        const char* s = JS_IsUndefined(l) ? NULL : JS_ToCString(ctx, l);
        if (getenv("IS_SHOW"))
            printf("  later: %s\n", s ? s : "-");
        check(!s || !strstr(s, "interrupted"), name, "a later turn of the loop handed the interrupt to script");
        if (s)
            JS_FreeCString(ctx, s);
    }
    JS_FreeValue(ctx, l);
    JS_FreeValue(ctx, g);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

int main(int argc, char** argv)
{
    size_t i;
    alarm(60);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (argc > 1 && !strstr(cases[i][0], argv[1]))
            continue;
        printf("case: %s\n", cases[i][0]);
        fflush(stdout);
        run_case(cases[i][0], cases[i][1]);
    }
    printf("interrupt_sites_api: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
