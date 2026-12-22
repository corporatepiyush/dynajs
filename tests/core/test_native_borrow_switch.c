// covers: c:src/vm/interpreter.inc.c c:src/builtins/builtin-typed-array.c -- the switch-dispatch interpreter releases native borrows
// Built without CONFIG_TAILCALL_INTERP, where the interpreter loop's fused o.m(x) call pushes its own native frame: each call
// shape releases its borrow on return, also under an outer holder, and 48 nested holders all stay held.
#include "dynajs.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static JSValue js_hold1(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    (void)this_val;
    (void)argc;
    if (!JS_GetArrayBuffer(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue js_hold(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    (void)this_val;
    (void)argc;
    if (!JS_GetArrayBuffer(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    return JS_Call(ctx, argv[1], JS_UNDEFINED, 0, NULL);
}

static JSValue js_borrowed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    return JS_NewBool(ctx, JS_IsArrayBufferBorrowed(ctx, argv[0]));
}

static const char src[] = "const o = { hold1, hold };\n"
                          "const bad = [];\n"
                          "const T = (ok, name) => { if (!ok) bad.push(name); };\n"
                          "const shared = new ArrayBuffer(8);\n"
                          "const shapes = {\n"
                          "  argument(x) { o.hold1(x); T(!borrowed(x), 'argument'); },\n"
                          "  local(x) { const y = x; o.hold1(y); T(!borrowed(y), 'local'); },\n"
                          "  plain(x) { hold1(x); T(!borrowed(x), 'plain'); },\n"
                          "  extra(x) { o.hold1(x, 1, 2); T(!borrowed(x), 'extra arguments'); },\n"
                          "  generator(x) { function* g(a) { o.hold1(a); T(!borrowed(a), 'generator'); } [...g(x)]; },\n"
                          "  map(x) { [x].map(hold1); T(!borrowed(x), 'map'); },\n"
                          "};\n"
                          "for (const name in shapes) {\n"
                          "  for (let k = 0; k < 3; k++) shapes[name](new ArrayBuffer(8));\n"
                          "  hold(shared, () => { shapes[name](new ArrayBuffer(8)); T(borrowed(shared), name + ': outer'); });\n"
                          "  T(!borrowed(shared), name + ': outer released');\n"
                          "}\n"
                          "const bufs = [];\n"
                          "const go = (i) => {\n"
                          "  if (i === 48) { T(bufs.every((b) => borrowed(b)), 'depth 48: all held'); return; }\n"
                          "  const b = new ArrayBuffer(8); bufs.push(b); o.hold(b, () => go(i + 1));\n"
                          "};\n"
                          "go(0);\n"
                          "T(bufs.every((b) => !borrowed(b)), 'depth 48: all released');\n"
                          "bad.join()\n";

int main(void)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = rt ? JS_NewContext(rt) : NULL;
    JSValue g, v;
    const char* s;
    int rc = 1;
    if (!ctx)
        return 1;
    alarm(60);
    JS_SetMaxStackSize(rt, 6 << 20);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "hold1", JS_NewCFunction(ctx, js_hold1, "hold1", 1));
    JS_SetPropertyStr(ctx, g, "hold", JS_NewCFunction(ctx, js_hold, "hold", 2));
    JS_SetPropertyStr(ctx, g, "borrowed", JS_NewCFunction(ctx, js_borrowed, "borrowed", 1));
    JS_FreeValue(ctx, g);
    v = JS_Eval(ctx, src, sizeof src - 1, "<switch>", 0);
    s = JS_IsException(v) ? NULL : JS_ToCString(ctx, v);
    if (!s) {
        JSValue e = JS_GetException(ctx);
        const char* m = JS_ToCString(ctx, e);
        printf("FAIL: the script threw: %s\n", m ? m : "?");
        if (!m)
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeCString(ctx, m);
        JS_FreeValue(ctx, e);
    } else if (*s) {
        printf("FAIL: %s\n", s);
    } else {
        rc = 0;
    }
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    printf("test_native_borrow_switch: %s\n", rc ? "failed" : "ok");
    return rc;
}
