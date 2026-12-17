// covers: c:src/modules/webauthn/webauthn-module.c c:src/modules/webauthn/webauthn-opts.c c:src/modules/webauthn/webauthn-ossl.c c:src/core/webauthnk/wak-att.c c:src/core/webauthnk/wak-client.c c:src/core/webauthnk/wak-verify.c -- rule 18 embedder rows for dyna:webauthn: a one-shot interrupt in an option or response getter, and forced allocation failure (malloc hook) across every exported call
// Usage: test_webauthn_api [CASE-SUBSTRING]; run from the repo root.
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int armed, fired, stale;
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

static JSValue h_probe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    if (JS_HasException(ctx)) {
        stale++;
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    return JS_UNDEFINED;
}

static unsigned long pm_alloc_n, pm_fail_at;
static int pm_failed;

#undef malloc
#undef calloc
#undef realloc
void* malloc(size_t n);
void* calloc(size_t k, size_t n);
void* realloc(void* p, size_t n);

static int pm_fail_now(void)
{
    if (pm_fail_at && ++pm_alloc_n == pm_fail_at) {
        pm_failed = 1;
        return 1;
    }
    return 0;
}

void* pm_t_malloc(size_t n)
{
    return pm_fail_now() ? NULL : malloc(n);
}

void* pm_t_calloc(size_t k, size_t n)
{
    return pm_fail_now() ? NULL : calloc(k, n);
}

void* pm_t_realloc(void* p, size_t n)
{
    return pm_fail_now() ? NULL : realloc(p, n);
}

static JSValue h_fail_alloc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t at = 0;
    (void)this_val;
    if (argc < 1 || JS_ToInt64(ctx, &at, argv[0]))
        return JS_EXCEPTION;
    pm_alloc_n = 0;
    pm_failed = 0;
    pm_fail_at = at > 0 ? (unsigned long)at : 0;
    return JS_UNDEFINED;
}

static JSValue h_alloc_failed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewBool(ctx, pm_failed);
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
static JSRuntime* new_rt(JSContext** pctx)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue g;
    js_std_set_worker_new_context_func(new_ctx);
    js_std_init_handlers(rt);
    ctx = new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    JS_SetInterruptHandler(rt, handler, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "arm", JS_NewCFunction(ctx, h_arm, "arm", 0));
    JS_SetPropertyStr(ctx, g, "probe", JS_NewCFunction(ctx, h_probe, "probe", 0));
    JS_SetPropertyStr(ctx, g, "failAlloc", JS_NewCFunction(ctx, h_fail_alloc, "failAlloc", 1));
    JS_SetPropertyStr(ctx, g, "allocFailed", JS_NewCFunction(ctx, h_alloc_failed, "allocFailed", 0));
    JS_FreeValue(ctx, g);
    *pctx = ctx;
    return rt;
}

static void free_rt(JSRuntime* rt, JSContext* ctx)
{
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

#define PRE                                                                                             \
    "const W = await import('dyna:webauthn'); const L = await import('./wa_lib.js');\n"                 \
    "function spin() { arm(); for (;;) {} }\n"                                                          \
    "const leak = (e) => { globalThis.leak = String(e); };\n"                                           \
    "const r = new L.Reg(), reg = r.build(), ro = r.options(), au = new L.Auth(), ab = au.build(), ao = au.options();\n" \
    "const trap = (o, k) => new Proxy(o, { get(t, p) { if (p === k) spin(); return Reflect.get(t, p); } });\n" \
    "const sync = (f) => { try { f(); } catch (e) { leak(e); } leak('after'); };\n"

static const char* const cases[][2] = {
    { "verifyRegistration: response getter spins", "sync(() => W.verifyRegistration(trap(reg, 'attestationObject'), ro));\n" },
    { "verifyRegistration: challenge getter spins", "sync(() => W.verifyRegistration(reg, trap(ro, 'challenge')));\n" },
    { "verifyRegistration: origin getter spins", "sync(() => W.verifyRegistration(reg, trap(ro, 'origin')));\n" },
    { "verifyRegistration: roots element spins", "sync(() => W.verifyRegistration(reg, { ...ro, roots: trap([new Uint8Array(4)], '0') }));\n" },
    { "verifyRegistration: formats element spins", "sync(() => W.verifyRegistration(reg, { ...ro, formats: trap(['none'], '0') }));\n" },
    { "verifyAuthentication: response getter spins", "sync(() => W.verifyAuthentication(trap(ab, 'signature'), ao));\n" },
    { "verifyAuthentication: publicKey getter spins", "sync(() => W.verifyAuthentication(ab, { ...ao, credential: trap(ao.credential, 'publicKey') }));\n" },
    { "verifyAuthentication: rpId getter spins", "sync(() => W.verifyAuthentication(ab, trap(ao, 'rpId')));\n" },
};

static void run_case(const char* name, const char* body)
{
    static char src[4096];
    JSContext* ctx;
    JSRuntime* rt;
    JSValue v, g, l;
    int rc;
    armed = 0;
    fired = 0;
    rt = new_rt(&ctx);
    snprintf(src, sizeof(src), "%s%s", PRE, body);
    v = js_std_await(ctx, JS_Eval(ctx, src, strlen(src), "tests/webauthn/<case>.js", JS_EVAL_TYPE_MODULE));
    rc = JS_IsException(v) ? -1 : 0;
    if (rc && !fired)
        js_std_dump_error(ctx);
    else if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    g = JS_GetGlobalObject(ctx);
    l = JS_GetPropertyStr(ctx, g, "leak");
    check(fired, name, "the handler fired");
    check(rc != 0, name, "the run ended with the interrupt");
    check(JS_IsUndefined(l), name, "user code never observed the interrupt");
    JS_FreeValue(ctx, l);
    JS_FreeValue(ctx, g);
    free_rt(rt, ctx);
}

static const char hook_src[] =
    "const W = await import('dyna:webauthn'); const L = await import('./wa_lib.js');\n"
    "const r = new L.Reg({ fmt: 'packed' }), reg = r.build(), au = new L.Auth(), ab = au.build(), ao = au.options();\n"
    "const ro = r.options({ roots: [r.pki.rootCert] }), cose = L.cbor(r.key.cose);\n"
    "const ops = [['reg', () => W.verifyRegistration(reg, ro)], ['auth', () => W.verifyAuthentication(ab, ao)], ['cose', () => W.parseCOSEKey(cose)],\n"
    "  ['client', () => W.parseClientData(reg.clientDataJSON)], ['authdata', () => W.parseAuthenticatorData(r.ad)], ['challenge', () => W.generateChallenge(64)]];\n"
    "let n = 0; const bad = [];\n"
    "for (const [name, op] of ops) { op();\n"
    "  for (let at = 1; at < 400; at++) { failAlloc(at); let e; try { op(); } catch (x) { e = x; } const failed = allocFailed(); failAlloc(0); probe();\n"
    "    if (!failed) { if (e) bad.push(name + ' no failure but ' + e); break; } n++;\n"
    "    if (e && !/out of memory/i.test(e.message)) bad.push(name + ' at ' + at + ': ' + e.message);\n"
    "    if (!e) bad.push(name + ' at ' + at + ': a failed allocation was swallowed'); }\n"
    "  op(); }\n"
    "globalThis.res = bad.length ? bad.slice(0, 6).join('; ') : (n ? 'ok ' + n : 'no allocation failed');\n";

static void run_hook(void)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v, g, r;
    const char* s;
    stale = 0;
    v = js_std_await(ctx, JS_Eval(ctx, hook_src, sizeof hook_src - 1, "tests/webauthn/<hook>.js", JS_EVAL_TYPE_MODULE));
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    g = JS_GetGlobalObject(ctx);
    r = JS_GetPropertyStr(ctx, g, "res");
    s = JS_ToCString(ctx, r);
    printf("alloc hook: %s\n", s ? s : "(no result)");
    check(s && !strncmp(s, "ok ", 3), "alloc hook", "every failing allocation throws out of memory and the call works afterwards");
    check(stale == 0, "alloc hook", "no call returned with an exception pending");
    if (s)
        JS_FreeCString(ctx, s);
    else
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, g);
    free_rt(rt, ctx);
}

int main(int argc, char** argv)
{
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (argc > 1 && !strstr(cases[i][0], argv[1]))
            continue;
        alarm(60);
        run_case(cases[i][0], cases[i][1]);
    }
    alarm(300);
    if (argc < 2 || strstr("alloc hook", argv[1]))
        run_hook();
    printf("webauthn_api: %d checks, %d failed\n", checks, fails);
    return fails || !checks ? 1 : 0;
}
