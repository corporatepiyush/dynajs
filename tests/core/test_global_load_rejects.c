/* The two internal module loads behind globals must not leave an unhandled rejection: dyn_global_install_from_module
   reports the dropped error on stderr, the RTC* getters throw it. Both modules are stand-ins whose init throws.
   Mutants: either JS_PromiseMarkHandled removed; the stderr report removed; the getters back on JS_LoadModule. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "dynajs.h"

int dyn_global_install_from_module(JSContext* ctx, const char* module, const char* holder, const char* const* pairs,
    int npairs);
void js_webrtc_install_globals(JSContext* ctx);

static int unhandled, tracked, failures;

static void check(int ok, const char* what)
{
    if (!ok) {
        failures++;
        printf("FAIL: %s\n", what);
    }
}

static void tracker(JSContext* ctx, JSValueConst promise, JSValueConst reason, JS_BOOL is_handled, void* opaque)
{
    (void)ctx;
    (void)promise;
    (void)reason;
    (void)opaque;
    unhandled += is_handled ? -1 : 1;
    tracked++;
}

static int boom_init(JSContext* ctx, JSModuleDef* m)
{
    (void)m;
    JS_ThrowInternalError(ctx, "boom-init");
    return -1;
}

static int probe_reads(JSContext* ctx, const char* want)
{
    static const char probe[] = "var m = 'no throw'; try { RTCPeerConnection; } catch (e) { m = e.message; } m";
    JSValue v = JS_Eval(ctx, probe, sizeof probe - 1, "<probe>", JS_EVAL_TYPE_GLOBAL);
    const char* s = JS_ToCString(ctx, v);
    int ok;

    JS_FreeValue(ctx, v);
    if (!s) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return 0;
    }
    ok = strcmp(s, want) == 0;
    JS_FreeCString(ctx, s);
    return ok;
}

static void drain(JSRuntime* rt)
{
    JSContext* c;
    while (JS_ExecutePendingJob(rt, &c) > 0) {
    }
}

int main(void)
{
    static const char* const pairs[] = { "x", "y" };
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    char err[4096] = "";
    FILE* tmp = tmpfile();
    size_t n = 0;
    int saved;

    if (!rt || !tmp || !(ctx = JS_NewContext(rt))) {
        printf("FAIL: setup\n");
        return 1;
    }
    JS_SetHostPromiseRejectionTracker(rt, tracker, NULL);
    check(JS_NewCModule(ctx, "dyna:boom", boom_init) != NULL, "stand-in module");
    check(JS_NewCModule(ctx, "dyna:webrtc", boom_init) != NULL, "stand-in webrtc");

    fflush(stderr);
    saved = dup(2);
    if (saved < 0 || dup2(fileno(tmp), 2) < 0) {
        printf("FAIL: stderr capture\n");
        return 1;
    }
    dyn_global_install_from_module(ctx, "dyna:boom", "__holder", pairs, 1);
    fflush(stderr);
    check(dup2(saved, 2) >= 0, "stderr restore");
    close(saved);
    drain(rt);
    rewind(tmp);
    n = fread(err, 1, sizeof err - 1, tmp);
    err[n] = 0;
    check(unhandled == 0, "install: no unhandled rejection left");
    check(strstr(err, "dyna:boom globals not installed") != NULL, "install: failure reported");
    check(strstr(err, "boom-init") != NULL, "install: the dropped error is shown");
    check(!JS_HasException(ctx), "install: no pending exception");

    unhandled = tracked = 0;
    js_webrtc_install_globals(ctx);
    check(probe_reads(ctx, "boom-init"), "webrtc getter rethrows the load error");
    drain(rt);
    check(tracked > 0, "webrtc: the load did reject");
    check(unhandled == 0, "webrtc: no unhandled rejection left");

    check(probe_reads(ctx, "boom-init"), "a second read rethrows it too");
    drain(rt);
    check(unhandled == 0, "webrtc second read: no unhandled rejection left");

    fclose(tmp);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    printf("test_global_load_rejects: %d failures\n", failures);
    return failures != 0;
}
