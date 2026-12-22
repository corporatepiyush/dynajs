#include "dynajs.h"
#include "dyna-nat.h"
#include "src/fuzz/fuzz_common.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static fz_env_t env;

void js_str_atom_unpin_all(JSRuntime* rt);

static const char SRC[] =
    "import { Realm, Script, VMError } from 'dyna:vm';\n"
    "const bad = (m) => { throw new Error('oracle: ' + m); };\n"
    "const KEYS = Script.generateKeyPair();\n"
    "const known = (e) => e instanceof VMError || e instanceof TypeError || e instanceof RangeError;\n"
    "const lim = { maxOps: 1, timeoutMs: 200, memoryLimitBytes: 1048576, maxStackBytes: 65536 };\n"
    "const outcome = (r, c) => { try { r.eval(c); return 'ok'; } catch (e) { if (!known(e)) throw e; return e instanceof VMError ? e.code : e.constructor.name; } };\n"
    "globalThis.__fz = (ab) => {\n"
    "    const b = new Uint8Array(ab);\n"
    "    const text = new TextDecoder().decode(b);\n"
    "    try { Script.fromBytecode(b, { verifyKey: KEYS.publicKey }); bad('a forged image was accepted'); } catch (e) {\n"
    "        if (!known(e)) throw e;\n"
    "        if (e instanceof VMError && !e.code.startsWith('VM_BYTECODE')) bad('forged image refused as ' + e.code);\n"
    "    }\n"
    "    const r1 = new Realm(lim), r2 = new Realm(lim), r3 = new Realm(lim);\n"
    "    try {\n"
    "        const direct = outcome(r1, text);\n"
    "        let s = null;\n"
    "        try { s = Script.compile(text); } catch (e) { if (!(e instanceof VMError) || e.code !== 'VM_SYNTAX') throw e; }\n"
    "        if (s === null) { if (direct !== 'VM_SYNTAX' && direct !== 'VM_TIMEOUT') bad('compile refused what eval ran: ' + direct); return; }\n"
    "        const compiled = outcome(r2, s);\n"
    "        const loaded = outcome(r3, Script.fromBytecode(s.toBytecode(), { trusted: true }));\n"
    "        if (direct !== 'VM_TIMEOUT' && compiled !== 'VM_TIMEOUT' && loaded !== 'VM_TIMEOUT' && (direct !== compiled || direct !== loaded)) bad('eval ' + direct + ' compile ' + compiled + ' bytecode ' + loaded);\n"
    "    } finally { r1.close(); r2.close(); r3.close(); }\n"
    "};\n";

static void init(JSContext* ctx)
{
    JSValue v;
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_all(ctx) < 0)
        fz_fail("js_nat_init_all");
#endif
    v = JS_Eval(ctx, SRC, sizeof SRC - 1, "<vm-fuzz>", JS_EVAL_TYPE_MODULE);
    fuzz_drain_or_abort(ctx, v);
    JS_FreeValue(ctx, v);
}

static void oracle_check(JSContext* ctx)
{
    JSValue x = JS_GetException(ctx);
    const char* m = JS_ToCString(ctx, x);
    if (m && !strncmp(m, "Error: oracle: ", 15)) {
        fprintf(stderr, "oracle: %s\n", m + 15);
        abort();
    }
    if (m)
        JS_FreeCString(ctx, m);
    JS_Throw(ctx, x);
}

static void run(fz_env_t* e, const uint8_t* data, size_t size)
{
    JSContext* ctx = e->ctx[0];
    JSValue g, f, r, a;
    fz_arm(500000000u, 0);
    g = JS_GetGlobalObject(ctx);
    f = JS_GetPropertyStr(ctx, g, "__fz");
    JS_FreeValue(ctx, g);
    if (JS_IsException(f))
        abort();
    a = JS_NewArrayBufferCopy(ctx, data, size);
    r = JS_Call(ctx, f, JS_UNDEFINED, 1, (JSValueConst*)&a);
    if (JS_IsException(r))
        oracle_check(ctx);
    fz_settle(ctx, r, NULL);
    JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, f);
    js_str_atom_unpin_all(e->rt);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size <= 4096)
        fz_one(&env, data, size);
    return 0;
}

int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    fz_args(*argc, *argv);
    fz_env_open(&env, 1, 256, init, run);
    return 0;
}
