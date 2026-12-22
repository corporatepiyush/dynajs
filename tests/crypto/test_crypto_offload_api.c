// covers: c:src/modules/crypto/crypto-rsa.c c:src/modules/crypto/crypto-ec.c c:src/modules/crypto/crypto-curve25519.c c:src/modules/crypto/crypto-jwt.c c:src/modules/crypto/crypto-hmac.c c:src/modules/crypto/crypto-module.c -- P-OFFMAIN public-key, JWT and HMAC offload under forced allocation failure and a one-shot embedder interrupt
// Part 1: every malloc of the six crypto sources (built with -Dmalloc=oa_malloc: the input copies made at the call and the pool-side buffers) fails in turn
// while the function runs under offload(); the call must reject or return the correct value, never crash or leak (san build), and the next call is exact.
// Part 2: an embedder handler that fires once (first poll after arm()) while offloads are in flight or settling must surface as the uncatchable interrupt,
// with no user code run after it (globalThis.leak unset; an offload that settles before arm() is ordinary code and is not recorded). Usage: test_crypto_offload_api [oom|interrupt]; run from the repo root.
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned long oa_n, oa_fail_at;
static int oa_failed;
static int armed, fired;
static int fails, checks;

#undef malloc
void* malloc(size_t n);

void* oa_malloc(size_t n)
{
    unsigned long k = __atomic_add_fetch(&oa_n, 1, __ATOMIC_SEQ_CST);
    if (oa_fail_at && k == oa_fail_at) {
        __atomic_store_n(&oa_failed, 1, __ATOMIC_SEQ_CST);
        return NULL;
    }
    return malloc(n);
}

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

static JSValue h_armed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewBool(ctx, armed);
}

static JSValue h_fail_alloc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t at = 0;
    (void)this_val;
    if (argc < 1 || JS_ToInt64(ctx, &at, argv[0]))
        return JS_EXCEPTION;
    __atomic_store_n(&oa_n, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&oa_failed, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&oa_fail_at, at > 0 ? (unsigned long)at : 0, __ATOMIC_SEQ_CST);
    return JS_UNDEFINED;
}

static JSValue h_alloc_failed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewBool(ctx, __atomic_load_n(&oa_failed, __ATOMIC_SEQ_CST));
}

static JSValue h_alloc_count(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewInt64(ctx, (int64_t)__atomic_load_n(&oa_n, __ATOMIC_SEQ_CST));
}

static JSValue h_gc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_UNDEFINED;
}

static JSValue h_check(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* what;
    (void)this_val;
    if (argc < 2 || !(what = JS_ToCString(ctx, argv[1])))
        return JS_EXCEPTION;
    checks++;
    if (!JS_ToBool(ctx, argv[0])) {
        fails++;
        printf("FAIL %s\n", what);
    }
    JS_FreeCString(ctx, what);
    return JS_UNDEFINED;
}

static JSContext* new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (ctx)
        js_nat_init_all(ctx);
    return ctx;
}

static const char oom_script[] =
    "import * as C from 'dyna:crypto';\n"
    "import { offload } from 'dyna:async';\n"
    "const te = new TextEncoder(), msg = te.encode('forced allocation failure'), big = new Uint8Array(70000).fill(3);\n"
    "const rsa = C.RSA.generate(2048), ec = C.ECDSA.generate('P-256'), ec2 = C.ECDSA.generate('P-256'), ed = C.ed25519Generate(), x1 = C.x25519Generate(), x2 = C.x25519Generate();\n"
    "const hk = new Uint8Array(32).fill(5);\n"
    "const hex = (u) => typeof u === 'string' ? u : (u instanceof Uint8Array ? Array.from(u, (b) => b.toString(16).padStart(2, '0')).join('') : JSON.stringify(u));\n"
    "const hs = C.jwtSign({ a: 1 }, hk, { alg: 'HS256' });\n"
    "const rsSig = C.RSA.sign('sha256', rsa.privateKey, msg), ecSig = C.ECDSA.sign('sha256', ec.privateKey, msg), edSig = C.ed25519Sign(ed.privateKey, msg);\n"
    "const rsTok = C.jwtSign({ a: 1 }, rsa.privateKey, { alg: 'RS256' });\n"
    "const CASES = [\n"
    "  ['HMAC', C.hmac, ['sha256', hk, big], true, true, true],\n"
    "  ['Ed25519Sign', C.ed25519Sign, [ed.privateKey, big], true, true, true],\n"
    "  ['Ed25519Verify', C.ed25519Verify, [ed.publicKey, msg, edSig], true, true, true],\n"
    "  ['X25519Derive', C.x25519Derive, [x1.privateKey, x2.publicKey], true, false, true],\n"
    "  ['ECDH.derive', C.ECDH.derive, [ec.privateKey, ec2.publicKey], true],\n"
    "  ['RSA.sign', C.RSA.sign, ['sha256', rsa.privateKey, big], true],\n"
    "  ['RSA.verify', C.RSA.verify, ['sha256', rsa.publicKey, msg, rsSig], true],\n"
    "  ['RSA.OAEP.seal', C.RSA.OAEP.seal, [rsa.publicKey, msg], false],\n"
    "  ['ECDSA.sign', C.ECDSA.sign, ['sha256', ec.privateKey, big], false],\n"
    "  ['ECDSA.verify', C.ECDSA.verify, ['sha256', ec.publicKey, msg, ecSig], true],\n"
    "  ['JWTSign HS256', C.jwtSign, [{ a: 1 }, hk, { alg: 'HS256' }], true, true, true],\n"
    "  ['JWTSign RS256', C.jwtSign, [{ a: 1 }, rsa.privateKey, { alg: 'RS256' }], true],\n"
    "  ['JWTVerify HS256', C.jwtVerify, [hs, hk, { algorithms: ['HS256'] }], true, true, true],\n"
    "  ['JWTVerify RS256', C.jwtVerify, [rsTok, rsa.publicKey, { algorithms: ['RS256'] }], true, false, true],\n"
    "  ['ECDSA.generate', C.ECDSA.generate, ['P-256'], 'keys'],\n"
    "  ['RSA.generate', C.RSA.generate, [2048], 'keys'],\n"
    "];\n"
    "let injected = 0, total = 0;\n"
    "for (const [name, fn, args, det, holdOnly, noMalloc] of CASES) {\n"
    "  const want = det === true ? hex(fn(...args)) : null;\n"
    "  failAlloc(0); await offload(fn, ...args); const per = allocCount(); failAlloc(0);\n"
    "  check(noMalloc ? per === 0 : per >= 1, name + ': the offloaded call reaches the hooked allocator (' + per + ' mallocs)');\n"
    "  for (let at = 1; at <= Math.max(per, 1) + 1; at++) {\n"
    "    let err = null, out;\n"
    "    failAlloc(at);\n"
    "    try { out = await offload(fn, ...args); } catch (e) { err = e; }\n"
    "    const failed = allocFailed();\n"
    "    failAlloc(0);\n"
    "    total++;\n"
    "    if (failed) injected++;\n"
    "    if (failed && holdOnly) check(err !== null && /memory/i.test(String(err)), name + ' alloc ' + at + ': a failed input copy rejects out of memory (' + err + ')');\n"
    "    else if (err === null && det === true) check(hex(out) === want, name + ' alloc ' + at + ': a call that survived is exact');\n"
    "    else if (err === null && det === 'keys') check(typeof out.privateKey === 'string' && out.privateKey.includes('PRIVATE KEY') && typeof out.publicKey === 'string', name + ' alloc ' + at + ': a generated pair is whole');\n"
    "    else if (err === null) check(out instanceof Uint8Array, name + ' alloc ' + at + ': a randomized result is whole');\n"
    "    else check(err instanceof Error, name + ' alloc ' + at + ': rejects with an Error (' + err + ')');\n"
    "    collect();\n"
    "    const again = await offload(fn, ...args);\n"
    "    if (det === true) check(hex(again) === want, name + ' alloc ' + at + ': exact afterwards');\n"
    "    else check(again !== undefined, name + ' alloc ' + at + ': works afterwards');\n"
    "  }\n"
    "}\n"
    "check(injected >= 15, 'allocations were reached: ' + injected + ' of ' + total);\n";

static void run_oom(void)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue g, v;
    if (!rt) {
        fails++;
        return;
    }
    js_std_set_worker_new_context_func(new_ctx);
    js_std_init_handlers(rt);
    ctx = new_ctx(rt);
    if (!ctx) {
        fails++;
        return;
    }
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "failAlloc", JS_NewCFunction(ctx, h_fail_alloc, "failAlloc", 1));
    JS_SetPropertyStr(ctx, g, "allocFailed", JS_NewCFunction(ctx, h_alloc_failed, "allocFailed", 0));
    JS_SetPropertyStr(ctx, g, "allocCount", JS_NewCFunction(ctx, h_alloc_count, "allocCount", 0));
    JS_SetPropertyStr(ctx, g, "collect", JS_NewCFunction(ctx, h_gc, "collect", 0));
    JS_SetPropertyStr(ctx, g, "check", JS_NewCFunction(ctx, h_check, "check", 2));
    JS_FreeValue(ctx, g);
    v = JS_Eval(ctx, oom_script, strlen(oom_script), "<crypto-offload-oom>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    if (JS_IsException(v)) {
        js_std_dump_error(ctx);
        fails++;
    }
    JS_FreeValue(ctx, v);
    js_std_loop(ctx);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

#define PRE                                                                                                                                  \
    "const spin = () => { setTimeout(() => { if (globalThis.leak === undefined) globalThis.leak = 'timer'; }, 50); arm(); for (;;) {} };\n" \
    "const leak = (e) => { if (armed()) globalThis.leak = String(e); };\n"                                                                 \
    "const { offload } = await import('dyna:async');\n"                                                                                    \
    "const C = await import('dyna:crypto');\n"                                                                                             \
    "const tiny = new Uint8Array(16), big = new Uint8Array(1 << 22);\n"                                                                    \
    "const rsa = C.RSA.generate(2048), ec = C.ECDSA.generate('P-256'), ed = C.ed25519Generate();\n"                                         \
    "for (let i = 0; i < 2000; i++) await offload(C.hmac, 'sha256', tiny, tiny);\n"

static const char* const cases[][2] = {
    { "warm hop, spin with a big RSA.sign in flight", "offload(C.RSA.sign, 'sha256', rsa.privateKey, big).then(leak, leak);\nspin();\n" },
    { "warm hop, spin inside a settled Ed25519Sign callback", "offload(C.ed25519Sign, ed.privateKey, tiny).then(() => spin(), leak);\n" },
    { "warm hop, burst of 64 ECDSA.verify in flight, spin in the 10th continuation", "const sg = C.ECDSA.sign('sha256', ec.privateKey, tiny); let n = 0; for (let i = 0; i < 64; i++) offload(C.ECDSA.verify, 'sha256', ec.publicKey, tiny, sg).then(() => { if (++n === 10) spin(); }, leak);\n" },
    { "RSA.generate in flight, spin", "offload(C.RSA.generate, 3072).then(leak, leak);\nspin();\n" },
    { "JWTSign RS256 in flight, spin between awaits", "const p = offload(C.jwtSign, { a: 1 }, rsa.privateKey, { alg: 'RS256' }).then(leak, leak); await offload(C.hmac, 'sha256', tiny, tiny); spin();\n" },
    { "HMAC over 4 MiB in flight, rejected offload, then spin", "offload(C.hmac, 'sha256', tiny, big).then(leak, leak); try { await offload(C.ed25519Sign, new Uint8Array(3), tiny); } catch (e) { } spin();\n" },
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
    JS_SetPropertyStr(ctx, g, "armed", JS_NewCFunction(ctx, h_armed, "armed", 0));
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
    checks += 2;
    if (!fired) {
        fails++;
        printf("  FAIL: [%s] the handler fired\n", name);
    }
    if (rc == 0) {
        fails++;
        printf("  FAIL: [%s] the run ended with the interrupt\n", name);
    }
    if (!JS_IsUndefined(l)) {
        const char* s = JS_ToCString(ctx, l);
        fails++;
        checks++;
        if (!s) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            printf("  FAIL: [%s] user code observed the interrupt (leak is not printable)\n", name);
        } else {
            printf("  FAIL: [%s] user code observed the interrupt (leak = %s)\n", name, s);
            JS_FreeCString(ctx, s);
        }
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
    int want_oom = argc < 2 || !strcmp(argv[1], "oom");
    int want_int = argc < 2 || !strcmp(argv[1], "interrupt");
    alarm(300);
    if (want_oom) {
        printf("part: allocation failure sweep\n");
        fflush(stdout);
        run_oom();
    }
    if (want_int)
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            printf("case: %s\n", cases[i][0]);
            fflush(stdout);
            run_case(cases[i][0], cases[i][1]);
        }
    printf("crypto_offload_api: %d checks, %d failed\n", checks, fails);
    return fails || !checks ? 1 : 0;
}
