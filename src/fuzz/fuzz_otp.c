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
    "import { HOTPGenerate, HOTPVerify, TOTPGenerate, TOTPVerify, KeyURIParse, KeyURIBuild } from 'dyna:otp';\n"
    "import { HMAC } from 'dyna:crypto';\n"
    "const bad = (m) => { throw new Error('oracle: ' + m); };\n"
    "const t = (f) => { try { return { v: f() }; } catch (e) { if (String(e && e.message).startsWith('oracle:')) throw e; return null; } };\n"
    "const ref = (key, ctr, digits, algo) => {\n"
    "    const m = new Uint8Array(8);\n"
    "    for (let i = 7, c = ctr; i >= 0; i--, c >>= 8n) m[i] = Number(c & 255n);\n"
    "    const h = HMAC(algo, key, m), o = h[h.length - 1] & 15;\n"
    "    return String(((h[o] & 127) * 16777216 + h[o + 1] * 65536 + h[o + 2] * 256 + h[o + 3]) % 10 ** digits).padStart(digits, '0');\n"
    "};\n"
    "const text = { decode: (b) => String.fromCharCode(...b) };\n"
    "const same = (a, b) => JSON.stringify(a, (_, v) => typeof v === 'bigint' ? 'n' + v : v) === JSON.stringify(b, (_, v) => typeof v === 'bigint' ? 'n' + v : v);\n"
    "globalThis.__fz = (sel, k, ab) => {\n"
    "    const b = new Uint8Array(ab), algo = ['sha1', 'sha256', 'sha512'][sel % 3], digits = 6 + (k % 3);\n"
    "    if (sel & 128) {\n"
    "        const uri = ((sel & 64) ? 'otpauth://' + ((sel & 32) ? 'hotp' : 'totp') + '/' : '') + text.decode(b);\n"
    "        const p = t(() => KeyURIParse(uri));\n"
    "        if (p) {\n"
    "            const built = t(() => KeyURIBuild(p.v));\n"
    "            if (!built) bad('KeyURIBuild refused a parsed key ' + uri);\n"
    "            const q = t(() => KeyURIParse(built.v));\n"
    "            if (!q || !same(q.v, p.v)) bad('parse(build(parse(x))) differs for ' + uri);\n"
    "        }\n"
    "        return;\n"
    "    }\n"
    "    let ctr = 0n;\n"
    "    for (let i = 0; i < 8; i++) ctr = ctr << 8n | BigInt(b[i] || 0);\n"
    "    if (k & 8) ctr = 0xffffffffffffffffn - (ctr & 3n);\n"
    "    const key = b.subarray(Math.min(8, b.length));\n"
    "    const g = t(() => HOTPGenerate(key, ctr, { digits, algo }));\n"
    "    if (!g) { if (key.length) bad('HOTPGenerate refused a non-empty key'); return; }\n"
    "    if (g.v !== ref(key, ctr, digits, algo)) bad('HOTP differs from RFC 4226 over dyna:crypto');\n"
    "    if (!HOTPVerify(key, ctr, g.v, { digits, algo })) bad('HOTPVerify refused its own code');\n"
    "    if (HOTPVerify(key, ctr, g.v + '\\0', { digits, algo }) || HOTPVerify(key, ctr, g.v.slice(1), { digits, algo })) bad('HOTPVerify took a code with a NUL or one digit short');\n"
    "    const at = Number(ctr % 100000000000n), period = 1 + (k & 63);\n"
    "    const c = TOTPGenerate(key, { atSec: at, period, digits, algo });\n"
    "    if (c !== ref(key, BigInt(Math.floor(at / period)), digits, algo)) bad('TOTP differs from HOTP of the time step');\n"
    "    if (!TOTPVerify(key, c, { atSec: at, period, digits, algo })) bad('TOTPVerify refused its own code');\n"
    "    for (const o of [{ digits: 5 }, { digits: 9 }, { algo: 'sha1\\0' }, { x: 1 }, { get digits() { throw new RangeError('g'); } }])\n"
    "        if (t(() => HOTPGenerate(key, ctr, o))) bad('HOTPGenerate took bad options');\n"
    "};\n";

static void init(JSContext* ctx)
{
    JSValue v;
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_all(ctx) < 0)
        fz_fail("js_nat_init_all");
#endif
    v = JS_Eval(ctx, SRC, sizeof SRC - 1, "<otp-fuzz>", JS_EVAL_TYPE_MODULE);
    fuzz_drain_or_abort(ctx, v);
    JS_FreeValue(ctx, v);
}

static void run(fz_env_t* e, const uint8_t* data, size_t size)
{
    JSContext* ctx = e->ctx[0];
    JSValue g, f, r, a[3];
    unsigned sel = size ? data[0] : 0, k = size > 1 ? data[1] : 0;
    const uint8_t* p = data + (size > 2 ? 2 : size);
    size_t n = size > 2 ? size - 2 : 0;
    int i;
    fz_arm(2000000000u, 0);
    g = JS_GetGlobalObject(ctx);
    f = JS_GetPropertyStr(ctx, g, "__fz");
    JS_FreeValue(ctx, g);
    if (JS_IsException(f) || !JS_IsFunction(ctx, f))
        fz_fail("no __fz");
    a[0] = JS_NewInt32(ctx, (int32_t)sel);
    a[1] = JS_NewInt32(ctx, (int32_t)k);
    a[2] = JS_NewArrayBufferCopy(ctx, n ? p : data, n);
    r = JS_Call(ctx, f, JS_UNDEFINED, 3, (JSValueConst*)a);
    if (JS_IsException(r)) {
        JSValue x = JS_GetException(ctx);
        const char* m = JS_ToCString(ctx, x);
        if (m && !strncmp(m, "Error: oracle: ", 15)) {
            fprintf(stderr, "%s\n", m);
            abort();
        }
        if (m)
            JS_FreeCString(ctx, m);
        JS_Throw(ctx, x);
    }
    fz_settle(ctx, r, NULL);
    for (i = 0; i < 3; i++)
        JS_FreeValue(ctx, a[i]);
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
