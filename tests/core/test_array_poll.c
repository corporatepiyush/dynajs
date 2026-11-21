// covers: c:src/serialize/bc_read.inc.c c:src/builtins/builtin-string.c c:src/builtins/poll.inc.c -- Array.prototype and String.raw loops over a length alone poll the interrupt handler
// A sparse or array-like receiver costs memory nothing and length everything (fuzz_eval: concat over new Array(2**31-1) ran
// about 50 s with no poll), so every generic per-index loop polls. Per op the handler counts its calls while armed on a
// length of 2^18 and must see at least APOLL_MIN of them; then a one-shot handler firing on the 3rd armed poll must end the
// eval with the uncatchable interrupt. No clock. indexOf and join already polled and are the controls.
// APOLL_ONLY=name picks ops; APOLL_VERBOSE=1 prints each count.
#include "dynajs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define APOLL_MIN 10

static int armed, fired, polls, fire_at, fails, checks;

static int handler(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (!armed)
        return 0;
    polls++;
    if (fire_at && !fired && polls >= fire_at) {
        fired = 1;
        return 1;
    }
    return 0;
}

static void check(int ok, const char* name, const char* what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("FAIL: %s: %s\n", name, what);
    }
}

static JSValue js_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    polls = 0;
    armed = 1;
    return JS_UNDEFINED;
}

static JSValue js_disarm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    armed = 0;
    return JS_NewInt32(ctx, polls);
}

typedef struct {
    const char* name;
    const char* op;
} op_t;

#define HOLES "{ length: N }"
#define AP "Array.prototype."

static const op_t OPS[] = {
    { "control-indexOf", AP "indexOf.call(" HOLES ", 1)" },
    { "control-join", AP "join.call(" HOLES ", '')" },
    { "concat", AP "concat.call([], { length: N, [Symbol.isConcatSpreadable]: true })" },
    { "concat-sparse", "[].concat(new Array(N))" },
    { "forEach", AP "forEach.call(" HOLES ", String)" },
    { "every", AP "every.call(" HOLES ", String)" },
    { "some", AP "some.call(" HOLES ", String)" },
    { "map", AP "map.call(" HOLES ", String)" },
    { "filter", AP "filter.call(" HOLES ", String)" },
    { "reduce", AP "reduce.call(" HOLES ", String, 0)" },
    { "reduce-seek", AP "reduce.call({ length: N, [N - 1]: 1 }, String)" },
    { "reduceRight", AP "reduceRight.call(" HOLES ", String, 0)" },
    { "reduceRight-seek", AP "reduceRight.call({ length: N, 0: 1 }, String)" },
    { "from", "Array.from(" HOLES ")" },
    { "slice", AP "slice.call(" HOLES ")" },
    { "splice-take", AP "splice.call(" HOLES ", 0, N)" },
    { "splice-shrink", AP "splice.call(" HOLES ", 0, 1)" },
    { "splice-grow", AP "splice.call(" HOLES ", 0, 0, 1)" },
    { "shift", AP "shift.call(" HOLES ")" },
    { "unshift", AP "unshift.call(" HOLES ", 1)" },
    { "copyWithin", AP "copyWithin.call(" HOLES ", 0, 1)" },
    { "flat", AP "flat.call(" HOLES ")" },
    { "flatMap", AP "flatMap.call(" HOLES ", String)" },
    { "string-raw", "String.raw({ raw: " HOLES " })" },
    { "find", AP "find.call(" HOLES ", Array.isArray)" },
    { "findIndex", AP "findIndex.call(" HOLES ", Array.isArray)" },
    { "findLast", AP "findLast.call(" HOLES ", Array.isArray)" },
    { "findLastIndex", AP "findLastIndex.call(" HOLES ", Array.isArray)" },
    { "from-mapped", "Array.from(" HOLES ", Array.isArray)" },
};

static JSContext* new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    JSValue g;
    if (!ctx)
        return NULL;
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "arm", JS_NewCFunction(ctx, js_arm, "arm", 0));
    JS_SetPropertyStr(ctx, g, "disarm", JS_NewCFunction(ctx, js_disarm, "disarm", 0));
    JS_SetPropertyStr(ctx, g, "N", JS_NewInt32(ctx, 1 << 18));
    JS_FreeValue(ctx, g);
    return ctx;
}

static int count_polls(const op_t* o)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = new_ctx(rt);
    char src[512];
    int n = -1;
    armed = fired = polls = fire_at = 0;
    JS_SetInterruptHandler(rt, handler, NULL);
    if (ctx) {
        JSValue v;
        snprintf(src, sizeof src, "arm(); void (%s); disarm()", o->op);
        v = JS_Eval(ctx, src, strlen(src), "<count>", 0);
        if (JS_IsException(v))
            JS_FreeValue(ctx, JS_GetException(ctx));
        else if (JS_ToInt32(ctx, &n, v))
            n = -1;
        JS_FreeValue(ctx, v);
        JS_FreeContext(ctx);
    }
    armed = 0;
    JS_FreeRuntime(rt);
    return n;
}

static void one_shot(const op_t* o)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = new_ctx(rt);
    char src[512];
    armed = fired = polls = 0;
    fire_at = 3;
    JS_SetInterruptHandler(rt, handler, NULL);
    if (ctx) {
        JSValue v;
        snprintf(src, sizeof src, "try { arm(); void (%s); } catch (e) {}", o->op);
        v = JS_Eval(ctx, src, strlen(src), "<shot>", 0);
        armed = 0;
        check(fired, o->name, "the one-shot handler fired inside the op");
        check(JS_IsException(v) && JS_HasUncatchableException(ctx), o->name, "the eval ends with the uncatchable interrupt");
        if (JS_IsException(v))
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, v);
        JS_FreeContext(ctx);
    }
    JS_FreeRuntime(rt);
}

int main(void)
{
    const char* only = getenv("APOLL_ONLY");
    size_t i;
    for (i = 0; i < sizeof OPS / sizeof OPS[0]; i++) {
        const op_t* o = &OPS[i];
        int n;
        if (only && *only && !strstr(o->name, only))
            continue;
        n = count_polls(o);
        if (getenv("APOLL_VERBOSE") || n < APOLL_MIN)
            printf("  %-18s %d polls\n", o->name, n);
        check(n >= APOLL_MIN, o->name, "polls the interrupt handler");
        if (n >= 3)
            one_shot(o);
    }
    printf("test_array_poll: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
