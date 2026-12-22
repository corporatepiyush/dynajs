// covers: c:src/vm/tailcall.inc.c c:src/builtins/builtin-iterator.c c:src/engine-internal.h -- switch dispatch has no value stack
// Built without CONFIG_TAILCALL_INTERP: the value-stack calls a fiber makes are no-ops that report no bytes and leave the
// struct untouched, and iterator helpers (whose prepared frames only exist under tail-call dispatch) still give the same
// results, re-entered from their own callbacks or not. The fiber cases themselves are test_fiber_stack.c.
#include "dynajs.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char src[] = "const src = () => [1, 2, 3, 4, 5, 6].values();\n"
                          "const kinds = [(s) => s.map((v) => v * 2), (s) => s.filter((v) => v % 2), (s) => s.flatMap((v) => [v, v]), (s) => s.map((v) => v).take(4).filter((v) => v)];\n"
                          "const out = [];\n"
                          "for (const make of kinds) {\n"
                          "    const h = make(src()), got = [];\n"
                          "    h.forEach((v) => { got.push(v); if (got.length === 1) got.push('n' + h.next().value); });\n"
                          "    out.push(got.join(), make(src()).reduce((a, v) => a + v, 0), make(src()).some((v) => v > 3), make(src()).toArray().join());\n"
                          "}\n"
                          "out.join('|');\n";

static const char want[] = "2,n4,6,8,10,12|42|true|2,4,6,8,10,12"
                           "|1,n3,5|9|true|1,3,5"
                           "|1,n1,2,2,3,3,4,4,5,5,6,6|42|true|1,1,2,2,3,3,4,4,5,5,6,6"
                           "|1,n2,3,4|10|true|1,2,3,4";

int main(void)
{
    JSRuntime* rt;
    JSContext* ctx;
    JSValueStack vs, zero;
    JSValue v;
    const char* s;
    int fails = 0;
    alarm(60);
    rt = JS_NewRuntime();
    ctx = rt ? JS_NewContext(rt) : NULL;
    if (!ctx)
        return 1;
    memset(&vs, 0, sizeof vs);
    memset(&zero, 0, sizeof zero);
    if (JS_EnterValueStack(rt, &vs) != 0) {
        printf("FAIL: switch dispatch holds no value-stack bytes\n");
        fails++;
    }
    v = JS_Eval(ctx, src, sizeof src - 1, "<helpers>", 0);
    JS_LeaveValueStack(rt, &vs);
    if (memcmp(&vs, &zero, sizeof vs)) {
        printf("FAIL: the value-stack struct changed\n");
        fails++;
    }
    s = JS_IsException(v) ? NULL : JS_ToCString(ctx, v);
    if (!s || strcmp(s, want)) {
        printf("FAIL: helpers: %s\n", s ? s : "(threw)");
        fails++;
    }
    if (s)
        JS_FreeCString(ctx, s);
    if (JS_IsException(v))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    printf("test_fiber_stack_switch: %d failed\n", fails);
    return fails ? 1 : 0;
}
