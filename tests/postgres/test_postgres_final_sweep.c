#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "../lib/dyn-oomrt.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int rows, fails;

static void row_fail(const char* row, const char* why)
{
    fprintf(stderr, "FAIL row %s: %s\n", row, why);
    fails++;
}

static void row_ok(const char* row)
{
    printf("row %s: ok\n", row);
}

static void print_exc(JSContext* ctx)
{
    JSValue e = JS_GetException(ctx);
    const char* s = JS_ToCString(ctx, e);
    if (!s)
        JS_FreeValue(ctx, JS_GetException(ctx));
    fprintf(stderr, "  exception: %s\n", s ? s : "(?)");
    if (s)
        JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, e);
}

static void run_row(const char* row, const char* src)
{
    JSRuntime* rt;
    JSContext* ctx;
    JSValue ret, g, held = JS_UNDEFINED, promise = JS_UNDEFINED;
    uint64_t base, before, after;
    int st_before, st_after;

    rows++;
    base = dyn_nat_bytes();
    rt = JS_NewRuntime();
    ctx = rt ? JS_NewContext(rt) : NULL;
    if (!rt || !ctx) {
        row_fail(row, "cannot create runtime/context");
        if (rt)
            JS_FreeRuntime(rt);
        return;
    }
    js_std_init_handlers(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader,
        js_module_check_attributes, NULL);
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_postgres(ctx) < 0) {
        print_exc(ctx);
        row_fail(row, "module init failed");
        goto done;
    }
#else
    row_fail(row, "built without CONFIG_NATIVE_MODULES");
    goto done;
#endif

    ret = JS_Eval(ctx, src, strlen(src), "<final-sweep>", JS_EVAL_TYPE_MODULE);
    if (JS_IsException(ret)) {
        print_exc(ctx);
        row_fail(row, "scenario eval threw");
        goto done;
    }
    JS_FreeValue(ctx, ret);

    g = JS_GetGlobalObject(ctx);
    held = JS_GetPropertyStr(ctx, g, "__held");
    promise = JS_GetPropertyStr(ctx, g, "__promise");
    if (JS_IsException(held) || JS_IsException(promise)) {
        JS_FreeValue(ctx, g);
        print_exc(ctx);
        row_fail(row, "reading the scenario globals threw");
        goto done;
    }
    JS_SetPropertyStr(ctx, g, "__held", JS_UNDEFINED);
    JS_SetPropertyStr(ctx, g, "__promise", JS_UNDEFINED);
    JS_FreeValue(ctx, g);
    if (!JS_IsObject(held) || !JS_IsObject(promise)) {
        row_fail(row, "scenario did not produce a client and a pending promise");
        goto done;
    }

    st_before = JS_PromiseState(ctx, promise);
    if (st_before != JS_PROMISE_PENDING) {
        row_fail(row, "precondition: the command settled before the forced dispose");
        goto done;
    }

    before = dyn_nat_bytes();
    JS_FreeValueRT(rt, held);
    held = JS_UNDEFINED;
    JS_RunGC(rt);
    after = dyn_nat_bytes();
    if (after != before) {
        row_fail(row, "a dropped client with a query in flight was finalized: the in-flight pin is gone");
        goto done;
    }

    st_after = JS_PromiseState(NULL, promise);
    if (st_after != JS_PROMISE_PENDING) {
        row_fail(row, st_after == JS_PROMISE_REJECTED ? "the in-flight promise rejected after a gc of its dropped client"
                                                      : "the in-flight promise fulfilled after a gc of its dropped client");
        goto done;
    }
    JS_FreeValueRT(rt, promise);
    promise = JS_UNDEFINED;
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    after = dyn_nat_bytes();
    if (after > base)
        row_fail(row, "the shutdown sweep never released the pinned client: its native bytes outlive the runtime");
    else
        row_ok(row);
    return;

done:
    JS_FreeValueRT(rt, held);
    JS_FreeValueRT(rt, promise);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static void foreign_next_oom_row(void)
{
    static const char SRC[] = "import { PostgreSQL } from \"dyna:postgres\";\n"
                              "const P = new PostgreSQL({ host: \"127.0.0.1\", port: 1, user: \"u\" });\n"
                              "globalThis.__next = Object.getPrototypeOf(P.queryIter(\"select 1\")).next;\n"
                              "globalThis.__pg = P;\n";
    const char* row = "pg-foreign-next-oom";
    JSRuntime* rt;
    JSContext* ctx;
    JSContext* jctx;
    JSValue g, next = JS_UNDEFINED, recv = JS_UNDEFINED, v;
    long n, threw = 0, settled = 0, leaked = 0;

    rows++;
    rt = oomrt_new();
    ctx = rt ? JS_NewContext(rt) : NULL;
    if (!rt || !ctx) {
        row_fail(row, "cannot create runtime/context");
        if (rt)
            JS_FreeRuntime(rt);
        return;
    }
    js_std_init_handlers(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_postgres(ctx) < 0) {
        print_exc(ctx);
        row_fail(row, "module init failed");
        goto done;
    }
#endif
    v = JS_Eval(ctx, SRC, strlen(SRC), "<foreign-next-oom>", JS_EVAL_TYPE_MODULE);
    if (JS_IsException(v)) {
        print_exc(ctx);
        row_fail(row, "scenario eval threw");
        goto done;
    }
    JS_FreeValue(ctx, v);
    g = JS_GetGlobalObject(ctx);
    next = JS_GetPropertyStr(ctx, g, "__next");
    JS_FreeValue(ctx, g);
    recv = JS_NewObject(ctx);
    if (!JS_IsFunction(ctx, next) || !JS_IsObject(recv)) {
        row_fail(row, "no PgRowStream next() to call");
        goto done;
    }
    for (n = 1; n <= 600; n++) {
        oomrt_fail_at = n;
        v = JS_Call(ctx, next, recv, 0, NULL);
        oomrt_fail_at = 0;
        if (JS_IsException(v)) {
            threw++;
            JS_FreeValue(ctx, JS_GetException(ctx));
            continue;
        }
        if (JS_HasException(ctx)) {
            if (!leaked)
                fprintf(stderr, "  fail point %ld: next() returned a promise with an exception still pending\n", n);
            leaked++;
            JS_FreeValue(ctx, JS_GetException(ctx));
        } else
            settled++;
        JS_FreeValue(ctx, v);
        while (JS_ExecutePendingJob(rt, &jctx) > 0)
            ;
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
    }
    printf("row %s: %ld fail points, %zu refused: %ld threw, %ld settled, %ld leaked a pending exception\n", row, n - 1, oomrt_refused, threw, settled, leaked);
    if (!oomrt_refused)
        printf("row %s: no coverage: this build refused no allocation (its allocator bypasses JSMallocFunctions)\n", row);
    if (leaked)
        row_fail(row, "the reject call's exception was left pending behind a returned promise");
    else if (!settled || (oomrt_refused && !threw))
        row_fail(row, "the sweep never reached both the throwing and the settling paths");
    else
        row_ok(row);
done:
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, recv);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static void connecting_row(const char* row, const char* body)
{
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    int lfd = socket(AF_INET, SOCK_STREAM, 0), cfd = -1, one = 1;
    char src[2048];
    JSRuntime* rt;
    JSContext* ctx;
    JSValue v;
    uint64_t base;

    rows++;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (lfd < 0 || setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) < 0 || bind(lfd, (struct sockaddr*)&a, sizeof a) < 0
        || listen(lfd, 8) < 0 || getsockname(lfd, (struct sockaddr*)&a, &al) < 0) {
        row_fail(row, "cannot open the silent listener");
        if (lfd >= 0)
            close(lfd);
        return;
    }
    snprintf(src, sizeof src,
        "import { PostgreSQL } from 'dyna:postgres';\n"
        "const P = new PostgreSQL({ host: '127.0.0.1', port: %d, user: 'u', connectTimeoutMs: 600000 });\n"
        "%s"
        "await new Promise((r) => setTimeout(r, 200));\n",
        ntohs(a.sin_port), body);
    base = dyn_nat_bytes();
    rt = JS_NewRuntime();
    ctx = rt ? JS_NewContext(rt) : NULL;
    if (!rt || !ctx) {
        row_fail(row, "cannot create runtime/context");
        if (rt)
            JS_FreeRuntime(rt);
        close(lfd);
        return;
    }
    js_std_init_handlers(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
#ifdef CONFIG_NATIVE_MODULES
    js_nat_init_all(ctx);
#endif
    js_std_add_helpers(ctx, -1, NULL);
    v = js_std_await(ctx, JS_Eval(ctx, src, strlen(src), "<final-sweep-connecting>", JS_EVAL_TYPE_MODULE));
    if (JS_IsException(v)) {
        print_exc(ctx);
        row_fail(row, "scenario threw");
    }
    JS_FreeValue(ctx, v);
    cfd = accept(lfd, NULL, NULL);
    if (cfd < 0)
        row_fail(row, "precondition: the client never reached the listener");
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    if (dyn_nat_bytes() > base)
        row_fail(row, "native bytes of the connecting client outlive the runtime");
    else if (cfd >= 0)
        row_ok(row);
    if (cfd >= 0)
        close(cfd);
    close(lfd);
}

int main(void)
{
    run_row("pg-final-sweep",
        "import { PostgreSQL } from \"dyna:postgres\";\n"
        "{\n"
        "  const P = new PostgreSQL({ host: \"127.0.0.1\", port: 1, user: \"u\" });\n"
        "  const q = P.query(\"SELECT 1\");\n"
        "  globalThis.__held = P;\n"
        "  globalThis.__promise = q;\n"
        "  q.catch(() => {});\n"
        "}\n");

    foreign_next_oom_row();
    connecting_row("pg-connecting-queued-query-free", "const q = P.query('SELECT 1'); q.catch(() => {}); globalThis.__keep = [P, q];\n");
    connecting_row("pg-connecting-two-queries-free", "const q = P.query('SELECT 1'), q2 = P.query('SELECT $1', [2]); q.catch(() => {}); q2.catch(() => {}); globalThis.__keep = [P, q, q2];\n");
    connecting_row("pg-connecting-iter-next-free", "const it = P.queryIter('SELECT 3'); const n = it.next(); n.catch(() => {}); globalThis.__keep = [P, it, n];\n");
    connecting_row("pg-connecting-two-queries-and-iter-free", "const q = P.query('SELECT 1'), q2 = P.query('SELECT $1', [2]); q.catch(() => {}); q2.catch(() => {}); const it = P.queryIter('SELECT 3'); const n = it.next(); n.catch(() => {}); globalThis.__keep = [P, q, q2, it, n];\n");
    connecting_row("pg-connecting-dropped-client-free", "{ const q = P.query('SELECT 1'); q.catch(() => {}); }\n");
    connecting_row("pg-connecting-pipeline-free", "const r = P.pipeline([['SELECT 1'], ['SELECT 2']]); r.catch(() => {}); globalThis.__keep = [P, r];\n");
    printf("test_postgres_final_sweep: rows=%d fails=%d\n", rows, fails);
    return fails ? 1 : 0;
}
