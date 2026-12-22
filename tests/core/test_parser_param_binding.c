// covers: c:src/parser/parser.inc.c -- functions with parameter expressions at the C level. Every allocation of compiling
// and evaluating them fails once: the run throws or gives the right value, never a silently different one (leaks and
// use-after-free are the san build's report). A bytecode image may mark any scoped variable as a parameter binding, which
// lists it twice for a direct eval: the table is sized for that (the san build reports the overflow otherwise).
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "engine-internal.h"
#include "../lib/dyn-oomrt.h"

#include <stdio.h>
#include <string.h>

static const struct {
    const char* src;
    const char* want;
} shapes[] = {
    { "(function (x, g = () => x) { x = 7; return g(); })(5)", "7" },
    { "(function (x, g = () => x) { var h = () => { x++; return x; }; return [h(), g()]; })(5)", "6,6" },
    { "(function ({ x }, g = () => x) { var x; x = 7; return [x, g()]; })({ x: 5 })", "7,5" },
    { "(function (x, g = () => x) { eval('var x = 3'); return [x, g()]; })(5)", "3,5" },
    { "(function (x, g = () => x) { var h = () => eval('x = 8'); h(); return [x, g()]; })(5)", "8,8" },
    { "(function (x, y = eval('x')) { return eval('var x; typeof x'); })(5)", "undefined" },
    { "(function (a = () => arguments) { arguments = 1; return a(); })()", "1" },
    { "(function (a = arguments = 7) { var arguments; return arguments; })()", "7" },
    { "(function (a = arguments = 7) { return (() => arguments)(); })()", "7" },
    { "new (class { m(a = () => eval('arguments.length')) { return a(); } })().m(undefined, 2)", "2" },
    { "(function f(x, g = () => x) { { function x() {} } eval('var f = 1'); return [x, g(), f]; })(5)", "5,5,1" },
    { "(function* (x, ...r) { var x; yield [x, r.length]; })(5, 6).next().value", "5,1" },
    { "(function (a, b = 1, { c } = { c: 2 }) { var c, d = a; function b() {} return [d, typeof b, c]; })(0)", "0,function,2" },
};

static int run(size_t i, long fail_at, int* refused)
{
    JSRuntime* rt;
    JSContext* ctx = NULL;
    JSValue v;
    const char* s = NULL;
    int bad = 0;

    oomrt_fail_at = 0;
    oomrt_refused = 0;
    rt = oomrt_new();
    if (rt)
        ctx = JS_NewContext(rt);
    if (!ctx) {
        printf("FAIL %zu: no context\n", i);
        return 1;
    }
    oomrt_fail_at = fail_at;
    v = JS_Eval(ctx, shapes[i].src, strlen(shapes[i].src), "<oom>", JS_EVAL_TYPE_GLOBAL);
    *refused = oomrt_refused != 0;
    oomrt_fail_at = 0;
    if (JS_IsException(v)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        if (!*refused) {
            printf("FAIL %zu: threw with no failed allocation: %s\n", i, shapes[i].src);
            bad = 1;
        }
    } else {
        s = JS_ToCString(ctx, v);
        if (!s || strcmp(s, shapes[i].want)) {
            printf("FAIL %zu at allocation %ld: got %s want %s: %s\n", i, fail_at, s ? s : "?", shapes[i].want, shapes[i].src);
            bad = 1;
        }
        if (s)
            JS_FreeCString(ctx, s);
    }
    JS_FreeValue(ctx, v);
    JS_RunGC(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return bad;
}

static int mark_params(JSValueConst fn)
{
    JSFunctionBytecode* b = JS_VALUE_GET_PTR(fn);
    int i, marked = 0;

    for (i = 0; i < b->var_count; i++) {
        JSBytecodeVarDef* vd = &b->vardefs[b->arg_count + i];
        if (vd->has_scope && vd->var_kind == JS_VAR_NORMAL) {
            vd->var_kind = JS_VAR_PARAM;
            marked++;
        }
    }
    for (i = 0; i < b->cpool_count; i++)
        if (JS_VALUE_GET_TAG(b->cpool[i]) == JS_TAG_FUNCTION_BYTECODE)
            marked += mark_params(b->cpool[i]);
    return marked;
}

static int crafted(void)
{
    static const char src[] = "(function () { { let a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8, i = 9, j = 10, k = 11, l = 12;"
                              " { let m = 13, n = 14; return eval('a + b + c + d + e + f + g + h + i + j + k + l + m + n'); } } })()";
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = rt ? JS_NewContext(rt) : NULL;
    JSValue code, v;
    int marked = 0, got = 0, bad;

    if (!ctx)
        return 1;
    code = JS_Eval(ctx, src, strlen(src), "<crafted>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_VALUE_GET_TAG(code) == JS_TAG_FUNCTION_BYTECODE)
        marked = mark_params(code);
    v = JS_EvalFunction(ctx, code);
    bad = marked < 14 || JS_IsException(v) || JS_ToInt32(ctx, &got, v) || got != 105;
    if (bad)
        printf("FAIL crafted image: marked %d, got %d\n", marked, got);
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return bad;
}

int main(void)
{
    size_t i;
    long points = 0;
    int fails = 0;

    for (i = 0; i < sizeof shapes / sizeof shapes[0]; i++) {
        int refused = 0;
        long n;
        fails += run(i, 0, &refused);
        for (n = 1; n < 20000; n++, points++) {
            fails += run(i, n, &refused);
            if (!refused || fails > 20)
                break;
        }
        if (n >= 20000) {
            printf("FAIL %zu: the sweep did not end\n", i);
            fails++;
        }
    }
    fails += crafted();
    printf("parser_param_binding: %zu shapes, %ld failed allocations, %d failures\n", sizeof shapes / sizeof shapes[0], points, fails);
    return fails || points < (long)(sizeof shapes / sizeof shapes[0]) ? 1 : 0;
}
