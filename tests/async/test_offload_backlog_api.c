// covers: c:src/core/dyn-pool.c c:src/dyna-fiber.inc.c c:src/modules/libc/libc-event-loop.c -- offloads above the pool queue while one completion stays unpublished
// This binary links its own dyn-pool.c, built -DDYN_POOL_RACE_WIDEN -Dusleep=ob_usleep: after gate() the hook holds one worker between claiming a completion
// slot and publishing it, until release(). The fiber resume is posted before that publish, so no later drain sees past the held slot and jobs wait behind a full
// ring: only the channel's notify (or the drain at submit) can start them. A case that stalls fails by watchdog (JS) or alarm (teardown). Run from the repo root.
// Usage: test_offload_backlog_api [CASE-SUBSTRING]
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "core/dyn-pool.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static _Atomic int gate;
static _Atomic int held;
static int armed, fired;
static int fails, checks;
static const char* current = "";

static void sleep_us(long us)
{
    struct timespec t = { us / 1000000, (us % 1000000) * 1000 };
    while (nanosleep(&t, &t)) { }
}

int ob_usleep(useconds_t us);

int ob_usleep(useconds_t us)
{
    int want = 1;
    if (atomic_compare_exchange_strong(&gate, &want, 2)) {
        int k;
        atomic_fetch_add(&held, 1);
        for (k = 0; k < 20000 && atomic_load(&gate) == 2; k++)
            sleep_us(1000);
        return 0;
    }
    sleep_us((long)us);
    return 0;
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

static int handler(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (armed && !fired) {
        fired = 1;
        return 1;
    }
    return 0;
}

static JSValue h_gate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    atomic_store(&gate, 1);
    return JS_UNDEFINED;
}

static JSValue h_release(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t ms = 0;
    (void)this_val;
    if (argc > 0 && JS_ToInt32(ctx, &ms, argv[0]))
        return JS_EXCEPTION;
    atomic_store(&gate, 3);
    if (ms > 0)
        sleep_us((long)ms * 1000);
    return JS_UNDEFINED;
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
    printf("  FAIL: [%s] stalled: %d offloads settled, the rest never ran\n", current, n);
    printf("offload_backlog_api: %d checks, %d failed\n", checks + 1, fails + 1);
    fflush(stdout);
    _exit(1);
}

#define PRE                                                                                        \
    "const { offload } = await import('dyna:async');\n"                                            \
    "const C = await import('dyna:crypto');\n"                                                     \
    "const F = await import('dyna:file');\n"                                                       \
    "const key = new Uint8Array(16), msg = new Uint8Array(64);\n"                                  \
    "const want = String(C.HMAC('sha256', key, msg));\n"                                           \
    "const self = F.readFile('tests/async/test_offload_backlog_api.c');\n"                         \
    "let n = 0;\n"                                                                                 \
    "const hmac = () => offload(C.HMAC, 'sha256', key, msg);\n"                                    \
    "const wd = () => setTimeout(() => stalled(n), 10000);\n"

static const char* const cases[][2] = {
    { "a burst above the queue behind an unpublished completion",
        "const t = wd(), all = []; gate();\n"
        "for (let i = 0; i < 32; i++) all.push(hmac().then((r) => { check(String(r) === want, 'exact'); if (++n === 8) release(); }));\n"
        "await Promise.all(all); check(n === 32, 'all 32 settled'); clearTimeout(t);\n" },
    { "a submit after every held completion is published and signalled",
        "const t = wd(), all = []; let more; gate();\n"
        "const one = (r) => { check(String(r) === want, 'exact'); if (++n === 8) { release(100); for (let k = 0; k < 4; k++) all.push(hmac().then(one)); more(); } };\n"
        "const added = new Promise((r) => { more = r; });\n"
        "for (let i = 0; i < 8; i++) all.push(hmac().then(one));\n"
        "await added; await Promise.all(all); check(n === 12, 'all 12 settled'); clearTimeout(t);\n" },
    { "one await at a time: the submit that finds the ring full still runs",
        "const t = wd(); gate();\n"
        "for (let i = 0; i < 40; i++) { const p = hmac(); if (i === 8) release(); check(String(await p) === want, 'exact'); n++; }\n"
        "check(n === 40, 'all 40 settled'); clearTimeout(t);\n" },
    { "the IO class (file reads)",
        "const t = wd(), all = []; gate();\n"
        "for (let i = 0; i < 32; i++) all.push(offload(F.readFile, 'tests/async/test_offload_backlog_api.c').then((r) => { check(r === self, 'exact'); if (++n === 8) release(); }));\n"
        "await Promise.all(all); check(n === 32, 'all 32 settled'); clearTimeout(t);\n" },
    { "both classes together, many rounds",
        "const t = wd();\n"
        "for (let round = 0; round < 20; round++) { const all = []; gate();\n"
        "  for (let i = 0; i < 40; i++) all.push((i & 1 ? hmac() : offload(F.readFile, 'tests/async/test_offload_backlog_api.c')).then((r) => { check(i & 1 ? String(r) === want : r === self, 'exact'); if (++n % 40 === 8) release(); }));\n"
        "  await Promise.all(all); release(); }\n"
        "check(n === 800, 'all settled'); clearTimeout(t);\n" },
};

static const char interrupt_case[] =
    "const { offload } = await import('dyna:async');\n"
    "const C = await import('dyna:crypto');\n"
    "const key = new Uint8Array(16), msg = new Uint8Array(64);\n"
    "const leak = (e) => { globalThis.leak = String(e); };\n"
    "let n = 0; gate();\n"
    "for (let i = 0; i < 32; i++) offload(C.HMAC, 'sha256', key, msg).then(() => { if (++n === 8) { release(100); arm(); for (;;) {} } }, leak);\n";

static const char abandon_case[] =
    "const { offload } = await import('dyna:async');\n"
    "const C = await import('dyna:crypto');\n"
    "const key = new Uint8Array(16), msg = new Uint8Array(64);\n"
    "gate();\n"
    "for (let i = 0; i < 32; i++) offload(C.HMAC, 'sha256', key, msg);\n";

static JSContext* new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (ctx)
        js_nat_init_all(ctx);
    return ctx;
}

static JSContext* open_runtime(JSRuntime** prt)
{
    static const struct {
        const char* name;
        JSCFunction* fn;
        int len;
    } host[] = { { "gate", h_gate, 0 }, { "release", h_release, 1 }, { "arm", h_arm, 0 }, { "check", h_check, 2 }, { "stalled", h_stalled, 1 } };
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue g;
    size_t i;
    js_std_set_worker_new_context_func(new_ctx);
    js_std_init_handlers(rt);
    ctx = new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    for (i = 0; i < sizeof(host) / sizeof(host[0]); i++)
        JS_SetPropertyStr(ctx, g, host[i].name, JS_NewCFunction(ctx, host[i].fn, host[i].name, host[i].len));
    JS_FreeValue(ctx, g);
    *prt = rt;
    return ctx;
}

static void close_runtime(JSRuntime* rt, JSContext* ctx)
{
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

static JSValue eval_module(JSContext* ctx, const char* pre, const char* body)
{
    static char src[8192];
    snprintf(src, sizeof(src), "%s%s", pre, body);
    return JS_Eval(ctx, src, strlen(src), "<case>", JS_EVAL_TYPE_MODULE);
}

static void settle(JSContext* ctx, JSValue v)
{
    v = js_std_await(ctx, v);
    if (JS_IsException(v)) {
        js_std_dump_error(ctx);
        check(0, "the module threw");
    }
    JS_FreeValue(ctx, v);
    check(js_std_loop(ctx) == 0, "the loop ended cleanly");
}

static void reset_gate(void)
{
    atomic_store(&gate, 0);
    atomic_store(&held, 0);
    armed = fired = 0;
}

static int begin(const char* only, const char* name)
{
    if (only && !strstr(name, only))
        return 0;
    current = name;
    reset_gate();
    printf("case: %s\n", name);
    fflush(stdout);
    return 1;
}

static void run_burst(const char* only)
{
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        JSRuntime* rt;
        JSContext* ctx;
        if (!begin(only, cases[i][0]))
            continue;
        ctx = open_runtime(&rt);
        settle(ctx, eval_module(ctx, PRE, cases[i][1]));
        check(atomic_load(&held) >= 1, "a completion was held unpublished");
        close_runtime(rt, ctx);
    }
}

static void run_interrupt(const char* only)
{
    JSRuntime* rt;
    JSContext* ctx;
    JSValue v, g, l;
    int rc;
    if (!begin(only, "an interrupt while jobs wait behind the full ring"))
        return;
    ctx = open_runtime(&rt);
    JS_SetInterruptHandler(rt, handler, NULL);
    v = js_std_await(ctx, eval_module(ctx, "", interrupt_case));
    rc = JS_IsException(v) ? -1 : 0;
    if (rc)
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    if (!rc)
        rc = js_std_loop(ctx);
    check(fired, "the handler fired");
    check(rc != 0, "the run ended with the interrupt");
    g = JS_GetGlobalObject(ctx);
    l = JS_GetPropertyStr(ctx, g, "leak");
    check(JS_IsUndefined(l), "no user code observed the interrupt");
    JS_FreeValue(ctx, l);
    JS_FreeValue(ctx, g);
    JS_SetInterruptHandler(rt, NULL, NULL);
    close_runtime(rt, ctx);
}

static void* releaser(void* arg)
{
    (void)arg;
    sleep_us(150000);
    atomic_store(&gate, 3);
    return NULL;
}

static void run_abandon(const char* only)
{
    JSRuntime* rt;
    JSContext *ctx, *jobctx;
    JSValue v;
    pthread_t th;
    if (!begin(only, "teardown with jobs behind the full ring and a held completion"))
        return;
    ctx = open_runtime(&rt);
    v = eval_module(ctx, "", abandon_case);
    check(!JS_IsException(v), "the module started");
    JS_FreeValue(ctx, v);
    while (JS_ExecutePendingJob(rt, &jobctx) > 0) { }
    check(pthread_create(&th, NULL, releaser, NULL) == 0, "releaser thread");
    close_runtime(rt, ctx);
    pthread_join(th, NULL);
    check(atomic_load(&held) >= 1, "a completion was held unpublished");
}

static void run_two_runtimes(const char* only)
{
    JSRuntime *rta, *rtb;
    JSContext *a, *b, *jobctx;
    JSValue va;
    uint64_t spawned0, spawned1, inline0, inline1;
    int live;
    if (!begin(only, "a second runtime on the thread while the first has jobs queued"))
        return;
    a = open_runtime(&rta);
    va = eval_module(a, PRE,
        "const t = wd(), all = []; gate();\n"
        "for (let i = 0; i < 32; i++) all.push(hmac().then((r) => { check(String(r) === want, 'exact'); if (++n === 8) release(); }));\n"
        "await Promise.all(all); check(n === 32, 'all 32 of the first runtime settled'); clearTimeout(t);\n");
    while (JS_ExecutePendingJob(rta, &jobctx) > 0) { }
    for (live = 0; live < 5000 && !atomic_load(&held); live++)
        sleep_us(1000);
    check(atomic_load(&held) == 1, "the first runtime's jobs are in flight");
    b = open_runtime(&rtb);
    dyn_fiber_stats(&spawned0, &inline0, &live);
    settle(b, eval_module(b, PRE,
                  "const t = wd(), all = [];\n"
                  "for (let i = 0; i < 12; i++) all.push(hmac().then((r) => { check(String(r) === want, 'exact'); n++; }));\n"
                  "await Promise.all(all); check(n === 12, 'all 12 of the second runtime settled'); clearTimeout(t);\n"));
    dyn_fiber_stats(&spawned1, &inline1, &live);
    check(inline1 == inline0 && spawned1 > spawned0, "the second runtime's offloads stayed off the JS thread");
    settle(a, va);
    close_runtime(rtb, b);
    close_runtime(rta, a);
    a = open_runtime(&rta);
    settle(a, eval_module(a, PRE,
                  "const t = wd(), all = []; gate();\n"
                  "for (let i = 0; i < 32; i++) all.push(hmac().then((r) => { if (++n === 8) release(); }));\n"
                  "await Promise.all(all); check(n === 32, 'a later runtime gets a fresh channel'); clearTimeout(t);\n"));
    close_runtime(rta, a);
}

static int order[8], order_n;

static void post_mark(JSContext* ctx, void* udata)
{
    (void)ctx;
    if (order_n < 8)
        order[order_n] = (int)(intptr_t)udata;
    order_n++;
}

static void run_unpost(const char* only)
{
    static const struct {
        int posts, drop, extra, expect_n;
        int expect[4];
    } rows[] = {
        { 3, 0, 0, 2, { 2, 3 } },
        { 3, 1, 0, 2, { 1, 3 } },
        { 3, 2, 0, 2, { 1, 2 } },
        { 3, 2, 1, 3, { 1, 2, 4 } },
        { 1, 0, 1, 1, { 4 } },
        { 3, 5, 0, 3, { 1, 2, 3 } },
        { 0, 5, 1, 1, { 4 } },
    };
    JSRuntime* rt;
    JSContext* ctx;
    size_t r;
    if (!begin(only, "a queued post can be withdrawn"))
        return;
    ctx = open_runtime(&rt);
    for (r = 0; r < sizeof(rows) / sizeof(rows[0]); r++) {
        JSLoopPost node[8];
        void* loop = js_std_loop_hold(ctx);
        int i, ok;
        check(loop != NULL, "a loop handle");
        for (i = 0; i < 8; i++) {
            node[i].fn = post_mark;
            node[i].udata = (void*)(intptr_t)(i + 1);
        }
        order_n = 0;
        for (i = 0; i < rows[r].posts; i++)
            js_std_loop_post(loop, &node[i]);
        js_std_loop_unpost(loop, &node[rows[r].drop]);
        if (rows[r].extra)
            js_std_loop_post(loop, &node[3]);
        while (order_n < rows[r].expect_n && js_std_loop_wait_posts(ctx)) { }
        ok = order_n == rows[r].expect_n;
        for (i = 0; ok && i < order_n; i++)
            ok = order[i] == rows[r].expect[i];
        check(ok, "the other posts run, in order");
        if (!ok)
            printf("    row %zu ran %d\n", r, order_n);
        js_std_loop_release(ctx);
    }
    close_runtime(rt, ctx);
}

int main(int argc, char** argv)
{
    const char* only = argc > 1 ? argv[1] : NULL;
    alarm(120);
    dyn_pool_set_default_threads(2);
    run_unpost(only);
    run_burst(only);
    run_interrupt(only);
    run_abandon(only);
    run_two_runtimes(only);
    printf("offload_backlog_api: %d checks, %d failed\n", checks, fails);
    return fails || !checks ? 1 : 0;
}
