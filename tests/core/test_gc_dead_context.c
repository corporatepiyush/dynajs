// covers: c:src/mm/js_malloc.inc.c c:src/object/shapes_objects_gc.inc.c -- a context freed by the cycle collector stays readable until the collection ends
// A finalizer that frees values through the context it was built in runs in the same collection that drops the context's last
// reference (a started server or watcher still alive at exit). Instances are made before and after the functions that hold the
// realm, so some finalizers run after the context went. Red under ASan when JS_FreeContext releases the memory at once.
#include "dynajs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static JSClassID cls;
static int finalized, wrong_rt;

typedef struct {
    JSContext* ctx;
    JSValue held;
} Res;

static void res_finalizer(JSRuntime* rt, JSValue val)
{
    Res* r = (Res*)JS_GetOpaque(val, cls);
    if (!r)
        return;
    if (JS_GetRuntime(r->ctx) != rt)
        wrong_rt++;
    JS_FreeValue(r->ctx, r->held);
    free(r);
    finalized++;
}

static void res_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    Res* r = (Res*)JS_GetOpaque(val, cls);
    if (r)
        JS_MarkValue(rt, r->held, mark_func);
}

static JSValue js_res(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    Res* r;
    JSValue obj = JS_NewObjectClass(ctx, (int)cls);
    (void)this_val;
    if (JS_IsException(obj))
        return obj;
    r = (Res*)malloc(sizeof *r);
    if (!r) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    r->ctx = ctx;
    r->held = argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    JS_SetOpaque(obj, r);
    return obj;
}

static int run(JSRuntime* rt, const char* src)
{
    static const JSClassDef def = { "Res", .finalizer = res_finalizer, .gc_mark = res_mark };
    JSContext* ctx = JS_NewContext(rt);
    JSValue global, v, proto;
    int ok;
    if (!ctx)
        return 0;
    if (!JS_IsRegisteredClass(rt, cls) && JS_NewClass(rt, cls, &def) < 0)
        return 0;
    proto = JS_NewObject(ctx);
    JS_SetClassProto(ctx, cls, proto);
    global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "res", JS_NewCFunction(ctx, js_res, "res", 1));
    JS_FreeValue(ctx, global);
    v = JS_Eval(ctx, src, strlen(src), "<t>", JS_EVAL_TYPE_GLOBAL);
    ok = !JS_IsException(v);
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    return ok;
}

int main(void)
{
    static const char* const SRC[] = {
        "globalThis.a = res(() => 1); globalThis.b = res({ f() { return a; } });",
        "function f() {} globalThis.keep = [res(f), f]; keep.push(res(keep));",
        "var o = {}; o.r = res(o); o.g = function () { return o; };",
        "class C { static r = res(C); m() { return res(this); } } globalThis.c = new C().m();",
        "(function () { const x = res(null); x.self = x; x.fn = () => x; globalThis.x = x; })();",
    };
    JSRuntime* rt = JS_NewRuntime();
    size_t i;
    int ran = 0;
    if (!rt)
        return 1;
    JS_NewClassID(&cls);
    for (i = 0; i < sizeof SRC / sizeof SRC[0]; i++)
        ran += run(rt, SRC[i]);
    JS_RunGC(rt);
    for (i = 0; i < sizeof SRC / sizeof SRC[0]; i++)
        ran += run(rt, SRC[i]);
    JS_FreeRuntime(rt);
    printf("test_gc_dead_context: %d scripts, %d finalized, %d wrong runtime\n", ran, finalized, wrong_rt);
    return ran == 10 && finalized >= 10 && !wrong_rt ? 0 : 1;
}
