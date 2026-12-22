// covers: c:src/core/dyn-pool.c c:src/core/dyn-spin.h c:src/modules/libc/libc-event-loop.c c:src/dyna-fiber.inc.c -- a one-shot embedder interrupt while the loop<->pool hop is spinning, warm and in flight
// An embedder whose handler fires once is not rescued by a later poll: the spin-then-park hop (loop-side post spin, worker spin claims) must never
// swallow the uncatchable "interrupted" error, hang on a completion it dropped, or run user code after it. Each case runs as a module in a fresh
// runtime: a serial offload warm-up opens the spin gates, then the case arms the handler (the first poll after arm() fires it) right before an endless
// loop, with offloads in flight or settling. A case passes when the event loop ends with an error, the handler fired and globalThis.leak is unset.
// Usage: test_offload_hop_interrupt_api [CASE-SUBSTRING]; run from the repo root.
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
    "const spin = () => { setTimeout(() => { if (globalThis.leak === undefined) globalThis.leak = 'timer'; }, 50); arm(); for (;;) {} };\n" \
    "const leak = (e) => { globalThis.leak = String(e); };\n"                                   \
    "const { offload } = await import('dyna:async');\n"                                         \
    "const { SHA256 } = await import('dyna:hash');\n"                                           \
    "const tiny = new Uint8Array(16), big = new Uint8Array(1 << 22);\n"                         \
    "for (let i = 0; i < 4000; i++) await offload(SHA256, tiny);\n"

static const char* const cases[][2] = {
    { "warm serial hop, then spin with a big offload in flight", "offload(SHA256, big).then(leak, leak);\nspin();\n" },
    { "warm serial hop, then spin inside a settled offload callback", "offload(SHA256, tiny).then(() => spin(), leak);\n" },
    { "warm serial hop, burst of 64 in flight, spin in the 10th continuation", "let n = 0; const ps = []; for (let i = 0; i < 64; i++) ps.push(offload(SHA256, tiny).then(() => { if (++n === 10) spin(); }, leak));\n" },
    { "warm hop, spin between two awaited offloads", "await offload(SHA256, tiny); setTimeout(() => { if (globalThis.leak === undefined) globalThis.leak = 'timer'; }, 50); arm(); for (;;) {}\n" },
    { "warm hop, rejected offload then spin", "try { await offload(() => 1); } catch (e) { } offload(SHA256, tiny).then(() => spin(), leak);\n" },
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
    JS_FreeValue(ctx, g);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

int main(int argc, char** argv)
{
    size_t i;
    alarm(120);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (argc > 1 && !strstr(cases[i][0], argv[1]))
            continue;
        printf("case: %s\n", cases[i][0]);
        fflush(stdout);
        run_case(cases[i][0], cases[i][1]);
    }
    printf("offload_hop_interrupt_api: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
