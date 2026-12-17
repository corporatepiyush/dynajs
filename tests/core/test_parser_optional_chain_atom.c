// covers: c:src/parser/parser.inc.c -- element access on a frozen constant followed by `?.[`: the property atom the
// constant propagator took for the first access was released again by every `?.[` link (use-after-free at compile time,
// release segfault with three links). argv[1] runs one shape; the san build reports the over-release per shape.
// "E['zzqk0'][0]?.[0]?.[0]" is a control: the plain [0] clears the state before the first `?.[`.
// The binding must be a frozen literal of primitives, or the propagator never takes the atom.
#include "dynajs.h"
#include "dyna-libc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* const shapes[] = {
    "E['zzqk0']?.[0];",
    "E['zzqk0']?.[0]?.[0];",
    "E['zzqk0']?.[0]?.[0]?.[0];",
    "E['zzqk0']?.[0]?.[0]?.[0]?.[0];",
    "E['zzqk1']?.length?.[0];",
    "E['zzqk1']?.[0]?.length?.[0];",
    "E['zzqk1']?.toString?.()?.[0];",
    "E['zzqk2']?.['zzqk3']?.[0];",
    "E.zzqk1?.[0]; E['zzqk1']?.['zzqk3']?.[0]?.[0];",
    "E['zzqk0']?.['x']?.['y'];",
    "(function () { return E['zzqk0']?.[0]?.[0]; })();",
    "(() => E['zzqk0']?.[0]?.[0])();",
    "E['zzqk0'][0]?.[0]?.[0];",
    "[E['zzqk0']?.[0], E['zzqk1']?.[1], E['zzqk2']?.[0]?.[0]];",
    "E['zzqk0']; E['zzqk0']?.[0]; E['zzqk1']?.[0];",
};

static const char head[] = "const E = Object.freeze({ zzqk0: 1, zzqk1: 'ab', zzqk2: 'cd' });\n";
static const char tail[] =
    "\nconst k = (n) => ['zz', 'qk', n].join('');\n"
    "if (E[k(0)] !== 1 || E[k(1)] !== 'ab' || E[k(2)] !== 'cd' || Object.keys(E).join() !== 'zzqk0,zzqk1,zzqk2')\n"
    "    throw new Error('property names damaged: ' + Object.keys(E).join());\n";

static int run(const char* shape, int flags)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = rt ? JS_NewContext(rt) : NULL;
    char src[2048];
    JSValue v;
    int bad;
    if (!ctx)
        return 1;
    snprintf(src, sizeof src, "%s%s%s", head, shape, tail);
    v = JS_Eval(ctx, src, strlen(src), "<chain>", flags);
    bad = JS_IsException(v);
    if (!bad && flags == JS_EVAL_TYPE_MODULE)
        bad = JS_PromiseState(ctx, v) == JS_PROMISE_REJECTED;
    if (bad) {
        JSValue e = flags == JS_EVAL_TYPE_MODULE && !JS_IsException(v) ? JS_PromiseResult(ctx, v) : JS_GetException(ctx);
        const char* s = JS_ToCString(ctx, e);
        printf("FAIL %s: %s\n", shape, s ? s : "?");
        if (s)
            JS_FreeCString(ctx, s);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, v);
    JS_RunGC(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return bad;
}

int main(int argc, char** argv)
{
    size_t i, n = sizeof shapes / sizeof shapes[0];
    int fails = 0, checks = 0;
    for (i = 0; i < n; i++) {
        if (argc > 1 && (size_t)atoi(argv[1]) != i)
            continue;
        fails += run(shapes[i], JS_EVAL_TYPE_GLOBAL);
        fails += run(shapes[i], JS_EVAL_TYPE_MODULE);
        checks += 2;
    }
    printf("parser_optional_chain_atom: %d checks, %d failed\n", checks, fails);
    return fails || !checks ? 1 : 0;
}
