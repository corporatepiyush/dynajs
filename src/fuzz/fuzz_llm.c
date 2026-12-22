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
    "import { MessageAccumulator, ChatCompletionAccumulator } from 'dyna:llm';\n"
    "const bad = (m) => { throw new Error('oracle: ' + m); };\n"
    "globalThis.__fz = (sel, k, ab) => {\n"
    "    const b = new Uint8Array(ab), chat = sel & 1, A = chat ? ChatCompletionAccumulator : MessageAccumulator;\n"
    "    const run = (parts) => {\n"
    "        const a = new A(), ev = [];\n"
    "        try { for (const p of parts) ev.push(...a.feed(p)); } catch (e) { return JSON.stringify(['err', e.name, e.message]); }\n"
    "        return JSON.stringify(['ok', ev, chat ? a.completion : a.message, a.done]);\n"
    "    };\n"
    "    const one = run([b]);\n"
    "    const step = 1 + (k % 17), parts = [];\n"
    "    for (let i = 0; i < b.length; i += step) parts.push(b.subarray(i, i + step));\n"
    "    if (run(parts) !== one) bad('chunked feed differs from one feed, step ' + step);\n"
    "    const cut = (k * 31) % (b.length + 1);\n"
    "    if (run([b.subarray(0, cut), new Uint8Array(0), b.subarray(cut)]) !== one) bad('two-part feed differs from one feed at ' + cut);\n"
    "    const h = new A();\n"
    "    for (const x of [1, null, undefined, {}, { toString: () => bad('feed called toString') }, [b]]) {\n"
    "        let threw = '';\n"
    "        try { h.feed(x); } catch (e) { if (String(e.message).startsWith('oracle:')) throw e; threw = e.name; }\n"
    "        if (threw !== 'TypeError') bad('feed accepted ' + typeof x + ' ' + threw);\n"
    "    }\n"
    "};\n";

static void init(JSContext* ctx)
{
    JSValue v;
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_all(ctx) < 0)
        fz_fail("js_nat_init_all");
#endif
    v = JS_Eval(ctx, SRC, sizeof SRC - 1, "<llm-fuzz>", JS_EVAL_TYPE_MODULE);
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
