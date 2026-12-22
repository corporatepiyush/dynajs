#ifndef DYN_OOMAT_H
#define DYN_OOMAT_H
/* A module script arms one failing engine allocation at an exact point with __failAt(n) and reports in __report. */
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "dyn-oomrt.h"

#include <stdio.h>
#include <string.h>

static JSValue oomat_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t n = 0;
    (void)this_val;
    if (argc > 0 && JS_ToInt32(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    oomrt_fail_at = n;
    return JS_UNDEFINED;
}

static JSContext* oomat_new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (ctx)
        js_nat_init_all(ctx);
    return ctx;
}

typedef struct {
    const char* name;
    JSCFunction* fn;
} oomat_fn_t;

/* 0: __report starts with "ok"; 1: it does not; 2: the script left no report */
static __attribute__((unused)) int oomat_run(const char* title, const char* src, const oomat_fn_t* extra, int nextra)
{
    JSRuntime* rt;
    JSContext* ctx;
    JSValue v, g;
    const char* report = NULL;
    int rc = 2, i;
    // without the small-block pools every engine allocation reaches the failing allocator
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    rt = oomrt_new();
    js_std_set_worker_new_context_func(oomat_new_ctx);
    js_std_init_handlers(rt);
    ctx = oomat_new_ctx(rt);
    if (!ctx)
        return 1;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__failAt", JS_NewCFunction(ctx, oomat_arm, "__failAt", 1));
    for (i = 0; i < nextra; i++)
        JS_SetPropertyStr(ctx, g, extra[i].name, JS_NewCFunction(ctx, extra[i].fn, extra[i].name, 1));
    v = JS_Eval(ctx, src, strlen(src), "<oomat>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    oomrt_fail_at = 0;
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    else
        js_std_loop(ctx);
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, g, "__report");
    if (JS_IsString(v))
        report = JS_ToCString(ctx, v);
    printf("%s: %s\n", title, report ? report : "no report (the script did not finish)");
    if (report) {
        rc = strncmp(report, "ok", 2) != 0;
        JS_FreeCString(ctx, report);
    }
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, g);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}
#endif
