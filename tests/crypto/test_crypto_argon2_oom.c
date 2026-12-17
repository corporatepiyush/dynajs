// covers: c:src/modules/crypto/crypto-argon2.c -- every libc allocation of Argon2id.verify fails in turn; the call rejects
// or throws, the caller's PHC string stays intact and verifies afterwards. The file is built with -Dmalloc=a2_t_malloc.
// A failed salt/tag allocation once released the PHC C string twice, freeing the caller's JS string: san build catches it.
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include <stdio.h>
#include <string.h>

static unsigned long a2_n, a2_fail_at;
static int a2_failed;
static int fails, checks;

#undef malloc
void* malloc(size_t n);

void* a2_t_malloc(size_t n)
{
    if (a2_fail_at && ++a2_n == a2_fail_at) {
        a2_failed = 1;
        return NULL;
    }
    return malloc(n);
}

static JSValue h_fail_alloc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t at = 0;
    (void)this_val;
    if (argc < 1 || JS_ToInt64(ctx, &at, argv[0]))
        return JS_EXCEPTION;
    a2_n = 0;
    a2_failed = 0;
    a2_fail_at = at > 0 ? (unsigned long)at : 0;
    return JS_UNDEFINED;
}

static JSValue h_alloc_failed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewBool(ctx, a2_failed);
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

static const char script[] =
    "import { Argon2id } from 'dyna:crypto';\n"
    "const pwd = 'correct horse', salt = new Uint8Array(16).fill(7);\n"
    "const phc = await Argon2id.hash(pwd, salt, { iterations: 1, memory: 64, parallelism: 1 });\n"
    "const copy = JSON.parse(JSON.stringify(phc));\n"
    "let injected = 0;\n"
    "for (let at = 1; at <= 8; at++) {\n"
    "    for (let round = 0; round < 3; round++) {\n"
    "        const s = JSON.parse(JSON.stringify(phc));\n"
    "        let err = null, out;\n"
    "        failAlloc(at);\n"
    "        try { out = await Argon2id.verify(s, pwd); } catch (e) { err = e; }\n"
    "        const failed = allocFailed();\n"
    "        failAlloc(0);\n"
    "        if (failed) { injected++; check(err !== null && /memory/i.test(String(err)), 'alloc ' + at + ': rejects out of memory, got ' + err + ' ' + out); }\n"
    "        else check(err === null && out === true, 'alloc ' + at + ': nothing injected, verifies');\n"
    "        collect();\n"
    "        check(s === copy && s.charCodeAt(1) === 97, 'alloc ' + at + ': the PHC string is intact');\n"
    "        check(await Argon2id.verify(s, pwd) === true, 'alloc ' + at + ': verifies afterwards');\n"
    "    }\n"
    "}\n"
    "check(injected >= 12, 'allocations were reached: ' + injected);\n";

static JSContext* new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (ctx)
        js_nat_init_all(ctx);
    return ctx;
}

int main(void)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue g, v;
    if (!rt)
        return 1;
    js_std_set_worker_new_context_func(new_ctx);
    js_std_init_handlers(rt);
    if (!(ctx = new_ctx(rt)))
        return 1;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "failAlloc", JS_NewCFunction(ctx, h_fail_alloc, "failAlloc", 1));
    JS_SetPropertyStr(ctx, g, "allocFailed", JS_NewCFunction(ctx, h_alloc_failed, "allocFailed", 0));
    JS_SetPropertyStr(ctx, g, "collect", JS_NewCFunction(ctx, h_gc, "collect", 0));
    JS_SetPropertyStr(ctx, g, "check", JS_NewCFunction(ctx, h_check, "check", 2));
    JS_FreeValue(ctx, g);
    v = JS_Eval(ctx, script, strlen(script), "<argon2-oom>", JS_EVAL_TYPE_MODULE);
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
    printf("crypto_argon2_oom: %d checks, %d failed\n", checks, fails);
    return fails || !checks ? 1 : 0;
}
