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
    "import { alloc, StructLayout } from 'dyna:ffi';\n"
    "const bad = (m) => { throw new Error('oracle: ' + m); };\n"
    "const L = new StructLayout([{ name: 'a', type: 'u8' }, { name: 'b', type: 'i32' }, { name: 'c', type: 'u16', length: 3 }, { name: 'd', type: 'u64' }]);\n"
    "const same = (x, y) => JSON.stringify(x, (k, v) => typeof v === 'bigint' ? String(v) : v) === JSON.stringify(y, (k, v) => typeof v === 'bigint' ? String(v) : v);\n"
    "globalThis.__fz = (ab) => {\n"
    "    const b = new Uint8Array(ab);\n"
    "    let i = 0;\n"
    "    const u8 = () => (i < b.length ? b[i++] : 0);\n"
    "    const buf = alloc(64), model = new Uint8Array(64), dv = new DataView(model.buffer), p = buf.pointer;\n"
    "    try {\n"
    "        for (let ops = 0; i < b.length && ops < 64; ops++) {\n"
    "            const op = u8() % 6, off = u8() % 80 - 8, v = u8();\n"
    "            const inr = (n) => off >= 0 && off + n <= 64;\n"
    "            const run = (f, n) => {\n"
    "                try { f(); } catch (e) {\n"
    "                    if (!(e instanceof RangeError || e instanceof TypeError)) throw e;\n"
    "                    if (inr(n)) bad('refused an in-range access at ' + off + ': ' + e.message);\n"
    "                    return false;\n"
    "                }\n"
    "                if (!inr(n)) bad('accepted an out-of-range access at ' + off);\n"
    "                return true;\n"
    "            };\n"
    "            if (op === 0) { if (run(() => p.writeU8(v, off), 1)) model[off] = v; }\n"
    "            else if (op === 1) { const w = (v * 16777619) >>> 0; if (run(() => p.writeU32(w, off), 4)) dv.setUint32(off, w, true); }\n"
    "            else if (op === 2) { let r; if (run(() => { r = p.readU8(off); }, 1) && r !== model[off]) bad('readU8 at ' + off); }\n"
    "            else if (op === 3) { let r; if (run(() => { r = p.readU32(off); }, 4) && r !== dv.getUint32(off, true)) bad('readU32 at ' + off); }\n"
    "            else if (op === 4) { const n = v % 24; let r; if (run(() => { r = p.copyBytes(n, off); }, n) && !same(Array.from(r), Array.from(model.subarray(off, off + n)))) bad('copyBytes at ' + off); }\n"
    "            else { const n = v % 24; if (run(() => p.writeI64(BigInt(v) - 100n, off), 8)) dv.setBigInt64(off, BigInt(v) - 100n, true); }\n"
    "        }\n"
    "        if (!same(Array.from(p.copyBytes(64)), Array.from(model))) bad('final contents differ from the model');\n"
    "        if (b.length >= L.size) {\n"
    "            const v = L.read(b.subarray(0, L.size)), out = L.alloc();\n"
    "            try { L.write(out, v); if (!same(v, L.read(out))) bad('struct round trip'); } finally { out.close(); }\n"
    "        }\n"
    "    } finally { buf.close(); }\n"
    "};\n";

static void init(JSContext* ctx)
{
    JSValue v;
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_all(ctx) < 0)
        fz_fail("js_nat_init_all");
#endif
    v = JS_Eval(ctx, SRC, sizeof SRC - 1, "<ffi-fuzz>", JS_EVAL_TYPE_MODULE);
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
