// covers: c:src/object/shapes_objects_gc.inc.c c:src/mm/js_malloc.inc.c -- a class id that was never registered (a class installer that failed)
// An installer that takes an id with JS_NewClassID and then fails in JS_NewClass leaves the id outside rt->class_count.
// Every public entry that takes that id must refuse it: no read past class_proto or class_array.
#include "dynajs.h"
#include <stdio.h>

static int fails, checks;

static void check(int ok, const char* what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

static int refused(JSContext* ctx, JSValue v)
{
    if (!JS_IsException(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (!JS_HasException(ctx))
        return 0;
    JS_FreeValue(ctx, JS_GetException(ctx));
    return 1;
}

int main(void)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = JS_NewContext(rt);
    JSClassID ids[3] = { 0, 0, 0 }, far = 0;
    JSValue proto, p, obj;
    int i;

    for (i = 0; i < 3; i++)
        JS_NewClassID(&ids[i]);
    for (i = 0; i < 4096; i++) {
        far = 0;
        JS_NewClassID(&far);
    }
    proto = JS_NewObject(ctx);
    for (i = 0; i < 3; i++) {
        JSClassID id = i == 2 ? far : ids[i];
        check(!JS_IsRegisteredClass(rt, id), "the id starts unregistered");
        check(refused(ctx, JS_NewObjectClass(ctx, (int)id)), "JS_NewObjectClass refuses");
        check(refused(ctx, JS_NewObjectProtoClass(ctx, proto, id)), "JS_NewObjectProtoClass refuses");
        check(refused(ctx, JS_NewObjectProtoClassBare(ctx, proto, id)), "JS_NewObjectProtoClassBare refuses");
        p = JS_GetClassProto(ctx, id);
        check(JS_IsNull(p), "JS_GetClassProto answers null");
        JS_FreeValue(ctx, p);
        JS_SetClassProto(ctx, id, JS_DupValue(ctx, proto));
        p = JS_GetClassProto(ctx, id);
        check(JS_IsNull(p) || JS_IsObject(p), "JS_GetClassProto after set");
        JS_FreeValue(ctx, p);
        check(!JS_HasException(ctx), "nothing left pending");
    }
    {
        JSClassDef def = { "Late", NULL, NULL, NULL, NULL };
        check(JS_NewClass(rt, ids[0], &def) == 0, "the id registers later");
        obj = JS_NewObjectClass(ctx, (int)ids[0]);
        check(!JS_IsException(obj) && JS_GetClassID(obj) == ids[0], "and then makes objects");
        JS_FreeValue(ctx, obj);
        check(refused(ctx, JS_NewObjectClass(ctx, (int)ids[1])), "its unregistered neighbour inside the table still refuses");
    }
    JS_FreeValue(ctx, proto);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    printf("test_class_unregistered: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
