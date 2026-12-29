// covers: c:src/modules/libc/libc-event-loop.c c:src/modules/libc/libc-worker.c -- the message-pipe wakeup across a queue drain
// Its own libc-event-loop.c, built -Dread=wk_read, puts a fault inside the waker clear; a stall fails by watchdog or alarm
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define WAKER_READ 16

enum { PASS_THROUGH, LATE_POST, EINTR_EMPTY, EINTR_QUEUED };

static _Atomic int fault, armed, go, posted;
static int fired, pipe_fd = -1;
static int fails, checks;
static const char* current = "";

static void sleep_ms(int ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&t, &t)) { }
}

static void wait_flag(_Atomic int* flag)
{
    int k;
    for (k = 0; k < 20000 && !atomic_load(flag); k++)
        sleep_ms(1);
}

static void check(int ok, const char* what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("  FAIL: [%s] %s\n", current, what);
        fflush(stdout);
    }
}

ssize_t wk_read(int fd, void* buf, size_t n);

ssize_t wk_read(int fd, void* buf, size_t n)
{
    int f;
    if (n != WAKER_READ)
        return read(fd, buf, n);
    pipe_fd = fd;
    f = atomic_exchange(&fault, PASS_THROUGH);
    if (f == PASS_THROUGH)
        return read(fd, buf, n);
    fired++;
    if (f == LATE_POST) {
        atomic_store(&go, 1);
        wait_flag(&posted);
        return read(fd, buf, n);
    }
    if (f == EINTR_EMPTY)
        check(read(fd, buf, n) > 0, "the pipe held the wake byte before the fault emptied it");
    errno = EINTR;
    return -1;
}

static JSValue h_gate_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    atomic_store(&armed, 1);
    return JS_UNDEFINED;
}

static JSValue h_gate_ready(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    wait_flag(&armed);
    return JS_UNDEFINED;
}

static JSValue h_gate_wait(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    wait_flag(&go);
    return JS_UNDEFINED;
}

static JSValue h_gate_posted(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    atomic_store(&posted, 1);
    return JS_UNDEFINED;
}

static JSValue h_pipe_bytes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int n = -1;
    (void)this_val;
    (void)argc;
    (void)argv;
    if (pipe_fd < 0 || ioctl(pipe_fd, FIONREAD, &n))
        n = -1;
    return JS_NewInt32(ctx, n);
}

static JSValue h_check(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* what;
    (void)this_val;
    if (argc < 2 || !(what = JS_ToCString(ctx, argv[1])))
        return JS_EXCEPTION;
    check(JS_ToBool(ctx, argv[0]), what);
    JS_FreeCString(ctx, what);
    return JS_UNDEFINED;
}

static JSValue h_stalled(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t n = -1;
    (void)this_val;
    if (argc > 0 && JS_ToInt32(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    printf("  FAIL: [%s] stalled after %d messages: a queued message lost its wakeup\n", current, n);
    printf("waker_race_api: %d checks, %d failed\n", checks + 1, fails + 1);
    fflush(stdout);
    _exit(1);
}

static void on_alarm(int sig)
{
    static const char msg[] = "  FAIL: the waker clear never returned (blocked or spinning on an empty pipe)\n";
    (void)sig;
    (void)!write(1, msg, sizeof(msg) - 1);
    _exit(1);
}

static JSContext* new_ctx(JSRuntime* rt)
{
    static const struct {
        const char* name;
        JSCFunction* fn;
        int len;
    } host[] = { { "gateArm", h_gate_arm, 0 }, { "gateReady", h_gate_ready, 0 },
        { "gateWait", h_gate_wait, 0 }, { "gatePosted", h_gate_posted, 0 },
        { "pipeBytes", h_pipe_bytes, 0 }, { "check", h_check, 2 }, { "stalled", h_stalled, 1 } };
    JSContext* ctx = JS_NewContext(rt);
    JSValue g;
    size_t i;
    if (!ctx)
        return NULL;
    js_nat_init_all(ctx);
    g = JS_GetGlobalObject(ctx);
    for (i = 0; i < sizeof(host) / sizeof(host[0]); i++)
        JS_SetPropertyStr(ctx, g, host[i].name, JS_NewCFunction(ctx, host[i].fn, host[i].name, host[i].len));
    JS_FreeValue(ctx, g);
    return ctx;
}

static void run(const char* only, const char* name, int f, const char* worker, const char* body)
{
    static char src[4096];
    char path[1024];
    const char* tmp = getenv("TMPDIR");
    JSRuntime* rt;
    JSContext* ctx;
    JSValue v;
    FILE* out;
    int bad;

    if (only && !strstr(name, only))
        return;
    current = name;
    printf("case: %s\n", name);
    fflush(stdout);
    snprintf(path, sizeof(path), "%s/waker_race_%d.js", tmp && *tmp ? tmp : "/tmp", (int)getpid());
    out = fopen(path, "w");
    bad = !out || fputs(worker, out) < 0;
    if ((out && fclose(out)) || bad) {
        check(0, "the worker script was written");
        return;
    }
    atomic_store(&armed, 0);
    atomic_store(&go, 0);
    atomic_store(&posted, 0);
    fired = 0;
    pipe_fd = -1;
    atomic_store(&fault, f);
    alarm(30);

    rt = JS_NewRuntime();
    js_std_set_worker_new_context_func(new_ctx);
    js_std_init_handlers(rt);
    ctx = new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);

    snprintf(src, sizeof(src),
        "const w = new Worker('%s'), got = [];\n"
        "const t = setTimeout(() => stalled(got.length), 10000);\n"
        "%s"
        "clearTimeout(t); w.onmessage = null;\n",
        path, body);
    v = JS_Eval(ctx, src, strlen(src), "<case>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    if (JS_IsException(v)) {
        js_std_dump_error(ctx);
        check(0, "the module threw");
    }
    JS_FreeValue(ctx, v);
    check(js_std_loop(ctx) == 0, "the loop ended cleanly");
    check(fired == 1, "the fault reached the waker clear");

    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    alarm(0);
    unlink(path);
}

#define ONE "gateReady(); Worker.parent.postMessage(1);\n"
#define RECEIVE(n)                                                                             \
    "await new Promise((done) => { w.onmessage = (e) => { got.push(e.data); "                  \
    "if (got.length === " #n ") done(); }; gateArm(); });\n"

int main(int argc, char** argv)
{
    const char* only = argc > 1 ? argv[1] : NULL;
    signal(SIGALRM, on_alarm);
    run(only, "a post that lands between the drain and the clear is delivered", LATE_POST,
        ONE "gateWait(); Worker.parent.postMessage(2); gatePosted();\n",
        "await new Promise((done) => { const h = (e) => { got.push(e.data); if (got.length === 2) done(); else w.onmessage = h; };"
        " w.onmessage = h; gateArm(); });\n"
        "check(String(got) === '1,2', 'both messages, in order');\n");
    run(only, "an interrupted clear that finds the pipe empty returns", EINTR_EMPTY, ONE,
        RECEIVE(1) "check(String(got) === '1', 'the message');\n");
    run(only, "an interrupted clear with the byte still queued is retried", EINTR_QUEUED, ONE,
        "await new Promise((done) => { w.onmessage = (e) => { got.push(e.data); "
        "check(pipeBytes() === 0, 'the pipe is empty once the queue is'); done(); }; gateArm(); });\n");
    printf("waker_race_api: %d checks, %d failed\n", checks, fails);
    return fails || !checks ? 1 : 0;
}
