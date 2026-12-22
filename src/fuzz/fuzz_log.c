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
    "import { Logger } from 'dyna:log';\n"
    "const bad = (m) => { throw new Error('oracle: ' + m); };\n"
    "const text = { decode: (b) => String.fromCharCode(...b) };\n"
    "let lines = [];\n"
    "const dest = (l) => { lines.push(l); };\n"
    "const json = new Logger({ dest, level: 'trace' }), plain = new Logger({ dest, level: 'trace', format: 'text' });\n"
    "const levels = ['trace', 'debug', 'info', 'warn', 'error', 'fatal'];\n"
    "globalThis.__fz = (sel, k, ab) => {\n"
    "    const b = new Uint8Array(ab), s = text.decode(b);\n"
    "    let w = '';\n"
    "    for (let i = 0; i + 1 < b.length && i < 64; i += 2) w += String.fromCharCode(b[i] << 8 | b[i + 1]);\n"
    "    const msg = (sel & 64) ? w : s, key = s.slice(0, k % 24), val = (sel & 32) ? w : s.slice(k % 24);\n"
    "    const level = levels[sel % 6], isText = sel & 8, L = isText ? plain : json;\n"
    "    const fields = {};\n"
    "    Object.defineProperty(fields, key, { value: val, enumerable: true, configurable: true, writable: true });\n"
    "    const log = (sel & 16) ? L.child(fields) : L;\n"
    "    lines = [];\n"
    "    if (sel & 16) log[level](msg); else log[level](fields, msg);\n"
    "    if (lines.length !== 1) bad('one call emitted ' + lines.length + ' lines');\n"
    "    const line = lines[0], body = line.endsWith('\\n') ? line.slice(0, -1) : line;\n"
    "    if (/[\\n\\r\\0]/.test(body)) bad('a raw line break or NUL inside the line ' + JSON.stringify(line));\n"
    "    if (!line.isWellFormed()) bad('line with a lone surrogate');\n"
    "    if (!isText) {\n"
    "        const o = JSON.parse(body);\n"
    "        if (o.msg !== msg.toWellFormed()) bad('msg differs ' + JSON.stringify([o.msg, msg]));\n"
    "        if (o.level !== level) bad('level differs');\n"
    "    }\n"
    "    lines = [];\n"
    "    const hostile = { a: 1, get [key + 'g']() { throw new RangeError('getter'); } };\n"
    "    try { L.info(hostile, msg); } catch (e) { if (e.message !== 'getter') throw e; }\n"
    "    if (lines.length > 1) bad('a throwing getter emitted ' + lines.length + ' lines');\n"
    "    if (lines.length === 1 && !lines[0].endsWith('\\n')) bad('partial line after a throwing getter');\n"
    "};\n";

static void init(JSContext* ctx)
{
    JSValue v;
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_all(ctx) < 0)
        fz_fail("js_nat_init_all");
#endif
    v = JS_Eval(ctx, SRC, sizeof SRC - 1, "<log-fuzz>", JS_EVAL_TYPE_MODULE);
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
