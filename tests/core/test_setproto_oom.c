/* URLSearchParams setup that cannot link its iterator prototype fails as a whole, never succeeds without it: every
   allocation of the setup is refused once. Mutant: a missing iterator prototype accepted (caught by the san run). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dynajs.h"
#include "../lib/dyn-oomrt.h"

JSValue dyn_sp_constructor(JSContext* ctx);

#define SWEEP_MAX 4000

static int failures;

static void drain(JSRuntime* rt)
{
    JSContext* c;
    int r;
    while ((r = JS_ExecutePendingJob(rt, &c)) != 0) {
        if (r < 0)
            JS_FreeValue(c, JS_GetException(c));
    }
}

static int truth(JSContext* ctx, const char* code)
{
    JSValue v = JS_Eval(ctx, code, strlen(code), "<check>", JS_EVAL_TYPE_GLOBAL);
    int r = JS_IsException(v) ? -1 : JS_ToBool(ctx, v);
    if (JS_IsException(v))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    return r;
}

static int sp_case(JSContext* ctx, long k, long* hit)
{
    JSValue v, g;
    int bad = 0;

    oomrt_fail_at = k;
    v = dyn_sp_constructor(ctx);
    *hit = k && !oomrt_fail_at;
    oomrt_fail_at = 0;
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    if (JS_IsException(v))
        return 0;
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "SP", v);
    JS_FreeValue(ctx, g);
    if (truth(ctx, "var it = new SP('a=1').entries(); 'next' in it") == 1)
        bad = truth(ctx, "Object.getPrototypeOf(Object.getPrototypeOf(it)) === Iterator.prototype") != 1;
    return bad;
}

static void sweep(const char* name, int (*run)(JSContext*, long, long*))
{
    long k, hit = 1, hits = 0, bad = 0;

    for (k = 1; k <= SWEEP_MAX && hit; k++) {
        JSRuntime* rt = oomrt_new();
        JSContext* ctx = rt ? JS_NewContext(rt) : NULL;
        if (!ctx || truth(ctx, "(Error.stackTraceLimit = 0) === 0") != 1) {
            printf("FAIL: %s: setup\n", name);
            failures++;
            return;
        }
        if (run(ctx, k, &hit)) {
            if (!bad++)
                printf("FAIL: %s: refused allocation %ld leaves a success without the prototype\n", name, k);
        }
        hits += hit;
        drain(rt);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
    printf("%s: %ld refused allocations, %ld bad\n", name, hits, bad);
    if (bad || !hits || hit)
        failures++;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    sweep("URLSearchParams", sp_case);
    printf("test_setproto_oom: %d failures\n", failures);
    return failures != 0;
}
