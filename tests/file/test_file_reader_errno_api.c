// covers: c:src/modules/file/file-reader.c -- a failed read reports its own errno, saved before the cleanup that follows it
// file-reader.c is compiled into this target with read and free routed here (tests/ctest/run.sh): an armed read fails with EIO
// and every free then leaves errno at EPERM, so an errno read after the cleanup surfaces as the wrong code.
// Usage: test_file_reader_errno_api; run from the repo root.
#undef read
#undef free
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int armed;

ssize_t fr_read(int fd, void* p, size_t n);
void fr_free(void* p);

ssize_t fr_read(int fd, void* p, size_t n)
{
    if (armed) {
        errno = EIO;
        return -1;
    }
    return read(fd, p, n);
}

void fr_free(void* p)
{
    free(p);
    if (armed)
        errno = EPERM;
}

static JSValue h_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    armed = 1;
    return JS_UNDEFINED;
}

static const char* const src =
    "const F = await import('dyna:file');\n"
    "const calls = [['read', (r) => r.read()], ['readAll', (r) => r.readAll()], ['readLine', (r) => r.readLine()],\n"
    "    ['readInto', (r) => r.readInto(new Uint8Array(8))], ['readBytes', (r) => r.readBytes()]];\n"
    "const open = calls.map(() => new F.FileReader('README.md'));\n"
    "arm();\n"
    "const bad = [];\n"
    "calls.forEach(([name, call], i) => { let code = 'returned'; try { call(open[i]); } catch (e) { code = e.code; } if (code !== 'EIO') bad.push(name + ' ' + code); });\n"
    "globalThis.result = bad.length ? bad.join(', ') : 'ok';\n";

int main(void)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue v, g, l;
    const char* s = NULL;
    int rc = 1;
    alarm(60);
    js_std_init_handlers(rt);
    ctx = JS_NewContext(rt);
    js_nat_init_all(ctx);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "arm", JS_NewCFunction(ctx, h_arm, "arm", 0));
    v = JS_Eval(ctx, src, strlen(src), "<case>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    armed = 0;
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    l = JS_GetPropertyStr(ctx, g, "result");
    if (!JS_IsUndefined(l))
        s = JS_ToCString(ctx, l);
    if (s && !strcmp(s, "ok"))
        rc = 0;
    printf("file_reader_errno_api: %s%s\n", rc ? "FAIL: " : "", s ? s : "did not run");
    if (s)
        JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, l);
    JS_FreeValue(ctx, g);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}
