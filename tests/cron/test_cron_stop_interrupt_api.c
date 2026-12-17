// covers: c:src/modules/cron/cron-sched.c -- a host that resumes after a one-shot interrupt in a run still gets stop() resolved
#include "../lib/dyn-oomat.h"

#include <stdlib.h>
#include <unistd.h>

static int armed, fired;

static int on_interrupt(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (!armed)
        return 0;
    armed = 0;
    fired++;
    return 1;
}

#define PRE                                                                                                        \
    "const C = await import('dyna:cron');\n"                                                                      \
    "globalThis.st = { stopped: false };\n"                                                                        \
    "const spin = () => { __arm(); for (;;) {} };\n"                                                              \
    "const halt = (s) => s.stop().then(() => { st.stopped = true; });\n"

static const struct {
    const char* name;
    const char* src;
} cases[] = {
    { "a sync job", PRE "const s = st.s = new C.Scheduler({ now: () => 999 });\n"
                    "s.add('a', '0 0 1 1 *', spin); s.runNow('a'); halt(s);\n" },
    { "an async job before its first await", PRE "const s = st.s = new C.Scheduler({ now: () => 999 });\n"
                                             "s.add('a', '0 0 1 1 *', async () => { spin(); }); s.runNow('a'); halt(s);\n" },
    { "a thenable returned by the job", PRE "const s = st.s = new C.Scheduler({ now: () => 999 });\n"
                                        "s.add('a', '0 0 1 1 *', () => ({ get then() { spin(); } })); s.runNow('a'); halt(s);\n" },
    { "onError", PRE "let t = 999; const s = st.s = new C.Scheduler({ now: () => t, onError: () => spin() });\n"
                 "s.add('a', '* * * * * *', () => { halt(s); throw new Error('boom'); }); s.start(); t = 1999;\n" },
    { "the clock while a run starts", PRE "let calls = -1; const s = st.s = new C.Scheduler({ now: () => {\n"
                                      "    if (calls >= 0 && ++calls === 2) { halt(s); spin(); } return 999; } });\n"
                                      "s.add('a', '0 0 1 1 *', () => 1); calls = 0; try { s.runNow('a'); } catch {}\n" },
    { "the clock while start() launches an @reboot run", PRE "let calls = -1; const s = st.s = new C.Scheduler({ now: () => {\n"
                                                        "    if (calls >= 0 && ++calls === 2) { halt(s); spin(); } return 999; } });\n"
                                                        "s.add('a', '@reboot', () => 1); calls = 0; try { s.start(); } catch {}\n" },
};

static JSValue js_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    armed = 1;
    return JS_UNDEFINED;
}

static int run_case(const char* name, const char* src)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue v, g;
    const char* out = NULL;
    int i, rc = 1, errors = 0;
    armed = fired = 0;
    js_std_set_worker_new_context_func(oomat_new_ctx);
    js_std_init_handlers(rt);
    ctx = oomat_new_ctx(rt);
    if (!ctx)
        return 1;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__arm", JS_NewCFunction(ctx, js_arm, "__arm", 0));
    JS_FreeValue(ctx, g);
    JS_SetInterruptHandler(rt, on_interrupt, NULL);
    v = JS_Eval(ctx, src, strlen(src), "<stop>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    // the host keeps running its loop after the interrupted turn
    for (i = 0; i < 20 && (js_std_loop(ctx) != 0); i++)
        errors++;
    v = JS_Eval(ctx, "st.stopped + ' running=' + st.s.running", strlen("st.stopped + ' running=' + st.s.running"), "<check>", 0);
    if (!JS_IsException(v))
        out = JS_ToCString(ctx, v);
    rc = !(fired == 1 && out && !strcmp(out, "true running=0"));
    printf("%s: [%s] stopped=%s interrupts=%d loop errors=%d\n", rc ? "FAIL" : "ok", name, out ? out : "?", fired, errors);
    if (out)
        JS_FreeCString(ctx, out);
    JS_FreeValue(ctx, v);
    JS_SetInterruptHandler(rt, NULL, NULL);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}

int main(void)
{
    size_t i;
    int fails = 0;
    alarm(900);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        fails += run_case(cases[i].name, cases[i].src);
    printf("cron_stop_interrupt: %zu cases, %d failed\n", sizeof(cases) / sizeof(cases[0]), fails);
    return fails ? 1 : 0;
}
