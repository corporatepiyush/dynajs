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
    "import { Lexer, Parser } from 'dyna:lexparse';\n"
    "const bad = (m) => { throw new Error('oracle: ' + m); };\n"
    "const FRAG = ['a', 'b', 'c', '[a-c]', '[^a]', '.', '\\\\d', '\\\\w', '(?:', ')', '|', '*', '+', '?', '{2}', '{1,3}', 'ab', 'x', '\\\\n', '[ \\\\t]'];\n"
    "const LEX = new Lexer([{ name: 'ws', pattern: '[ \\\\t\\\\n]+', skip: true }, { name: 'num', pattern: '\\\\d+' }, { name: 'id', pattern: '[a-z]+' }, { name: 'op', pattern: '[-+*/(),;=]' }]);\n"
    "const GR = ['s <- e*', 'e <- id / num / op', 's <- (id num?)+ ;', 's <- pratt p { infix left 5 \\'+\\' prefix 9 \\'-\\' }\\np <- id / num', 'a <- b\\nb <- num / \\'(\\' a \\')\\''];\n"
    "globalThis.__fz = (ab) => {\n"
    "    const b = new Uint8Array(ab);\n"
    "    if (!b.length) return;\n"
    "    const mode = b[0] & 1, rest = b.subarray(1);\n"
    "    if (mode === 0) {\n"
    "        let pat = '';\n"
    "        for (let i = 0; i < rest.length && i < 24; i++) pat += rest[i] < 128 ? FRAG[rest[i] % FRAG.length] : String.fromCharCode(rest[i] % 95 + 32);\n"
    "        let lx;\n"
    "        try { lx = new Lexer([{ name: 'r', pattern: pat }, { name: 'any', pattern: '[^\\\\n]', ignoreCase: (b[0] & 2) !== 0 }], { maxStates: 4096 }); } catch (e) { if (!(e instanceof RangeError)) throw e; return; }\n"
    "        const txt = rest.length > 24 ? rest.subarray(24) : rest;\n"
    "        const r = lx.tokenize(txt);\n"
    "        let prev = 0;\n"
    "        for (let i = 0; i < r.count; i++) {\n"
    "            if (r.starts[i] < prev || r.ends[i] <= r.starts[i] || r.ends[i] > txt.length) bad('span order');\n"
    "            if (r.kinds[i] !== Lexer.ERROR) {\n"
    "                const one = lx.tokenize(txt.subarray(r.starts[i], r.ends[i]));\n"
    "                if (one.count !== 1 || one.kinds[0] !== r.kinds[i] || one.ends[0] !== one.starts[0] + (r.ends[i] - r.starts[i])) bad('token alone differs');\n"
    "            }\n"
    "            prev = r.ends[i];\n"
    "        }\n"
    "        if (r.kinds.length !== r.count || r.starts.length !== r.count) bad('column length');\n"
    "    } else {\n"
    "        const g = GR[rest[0] % GR.length], p = new Parser(g, LEX, { maxSteps: 200000, maxNodes: 4096 });\n"
    "        const src = new TextDecoder().decode(rest.subarray(1));\n"
    "        let r;\n"
    "        try { r = p.parse(src); } catch (e) { if (!(e instanceof SyntaxError || e instanceof RangeError)) throw e; return; }\n"
    "        const t = r.tree;\n"
    "        for (let i = 0; i < t.size; i++) {\n"
    "            const [s, e] = t.span(i), par = t.parent(i);\n"
    "            if (e < s || e > r.tokens.count) bad('span');\n"
    "            if (par >= 0) { const [ps, pe] = t.span(par); if (s < ps || e > pe) bad('child outside parent'); }\n"
    "        }\n"
    "        if (t.size !== p.parse(src).tree.size) bad('not deterministic');\n"
    "    }\n"
    "};\n";

static void init(JSContext* ctx)
{
    JSValue v;
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_all(ctx) < 0)
        fz_fail("js_nat_init_all");
#endif
    v = JS_Eval(ctx, SRC, sizeof SRC - 1, "<lexparse-fuzz>", JS_EVAL_TYPE_MODULE);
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
