// covers: c:src/modules/vserialize/vserialize-encode.c c:src/modules/vserialize/vserialize-decode.c c:src/modules/vserialize/vserialize-bson.c c:src/modules/vserialize/vserialize-clone.c -- a one-shot embedder interrupt stops every dyna:serialize walk
// The handler fires once, on the first poll after arm(). Each case builds its input first, then arms and makes ONE native
// call over many values; the run must end with the interrupt and user code must never observe it (globalThis.leak unset).
// Nothing but the native walk polls between arm() and the end of the call, so a walk without a poll leaves "not fired".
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

static void check(int ok, const char* name, const char* what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("  FAIL: [%s] %s\n", name, what);
    }
}

#define PRE                                                                                  \
    "const S = await import('dyna:serialize');\n"                                            \
    "const N = 60000;\n"                                                                     \
    "const ints = Array.from({ length: N }, (_, i) => i);\n"                                 \
    "const run = (f) => { arm(); try { f(); globalThis.leak = 'returned'; } catch (e) { globalThis.leak = String(e); } };\n"

static const char* const cases[][2] = {
    { "MsgPackEncode array", "run(() => S.MsgPackEncode(ints));" },
    { "CBOREncode holes", "const a = new Array(N); run(() => S.CBOREncode(a));" },
    { "CBORCanonical map", "const o = {}; for (let i = 0; i < N; i++) o['k' + i] = i; run(() => S.CBORCanonical(o));" },
    { "ValueHash", "run(() => S.ValueHash(ints));" },
    { "MsgPackDecode", "const b = S.MsgPackEncode(ints); run(() => S.MsgPackDecode(b));" },
    { "CBORDecode", "const b = S.CBOREncode(ints); run(() => S.CBORDecode(b));" },
    { "CBORDecode nested tags", "const b = new Uint8Array(N * 2 + 3); b[0] = 0x9A; b[1] = 0; b[2] = 0; const c = new Uint8Array(5 + N * 2); c[0] = 0x9A; c[1] = 0; c[2] = (N >> 16) & 255; c[3] = (N >> 8) & 255; c[4] = N & 255; for (let i = 0; i < N; i++) { c[5 + i * 2] = 0xC1; c[6 + i * 2] = 1; } run(() => S.CBORDecode(c));" },
    { "BSONEncode array", "run(() => S.BSONEncode({ a: ints }));" },
    { "BSONEncode holes", "const a = new Array(N); run(() => S.BSONEncode({ a }));" },
    { "BSONDecode array", "const b = S.BSONEncode({ a: ints }); run(() => S.BSONDecode(b));" },
    { "BSONDecode keys", "const o = {}; for (let i = 0; i < N; i++) o['k' + i] = 1; const b = S.BSONEncode(o); run(() => S.BSONDecode(b));" },
    { "structuredClone primitives", "run(() => S.structuredClone(ints));" },
    { "structuredClone objects", "const a = Array.from({ length: N }, () => ({})); run(() => S.structuredClone(a));" },
    { "structuredClone transfer list", "const t = Array.from({ length: 300 }, () => new ArrayBuffer(1)); run(() => S.structuredClone(1, { transfer: t }));" },
};

static void run_case(const char* name, const char* body)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = JS_NewContext(rt);
    JSValue v, g, l;
    char src[2048];
    int rc;
    armed = 0;
    fired = 0;
    js_std_init_handlers(rt);
    js_nat_init_all(ctx);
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
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    l = JS_GetPropertyStr(ctx, g, "leak");
    check(armed, name, "the case armed");
    check(fired, name, "the walk polled the handler");
    check(rc != 0, name, "the run ended with the interrupt");
    if (!JS_IsUndefined(l)) {
        const char* s = JS_ToCString(ctx, l);
        char what[256];
        if (!s) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            check(0, name, "user code ran after the call");
        } else {
            snprintf(what, sizeof(what), "user code ran after the call (leak = %s)", s);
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
    printf("serialize_interrupt_api: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
