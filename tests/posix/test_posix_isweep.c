// covers: c:src/modules/posix/posix-module.c c:src/modules/libc/libc-posix.c c:src/modules/libc/libc-os.c c:src/modules/libc/libc-worker.c c:src/modules/sys/sys-proc.c c:src/modules/sys/sys-spawn.c c:src/modules/libc/libc-blob.c -- dyna:posix and the phase-A additions under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/async/test_async_isweep.c is the template):
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N; posix.sleep checks it after each 20 ms slice, so a
//             sleep that drops the -1 of JS_CheckInterrupt lets JS run on and the case fails;
//  oom:       tests/lib/dyn-oomrt.h refuses allocation N once (about 200 points per case); each run must end without a crash and,
//             when it ends normally, with no exception left pending (PosixError creation, handler registration, Exec/Spawn option
//             parsing and openAsBlob all allocate on their error paths).
// Spawn wait (F1): the child is reaped by a reactor hook that settles p.wait(); an interrupt inside that settle (or in a then getter
// it reaches) must stay uncatchable through js_os_poll, and an OOM in Spawn class registration must fail the import cleanly.
// __cloexec(fd) is fcntl(fd, F_GETFD) & FD_CLOEXEC: the kernel's own answer that posix.open/pipe/dup set close-on-exec and dup2 does not.
// Usage: test_posix_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

static JSValue posix_isweep_cloexec(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd, fl;
    (void)this_val;
    (void)argc;
    if (JS_ToInt32(ctx, &fd, argv[0]))
        return JS_EXCEPTION;
    fl = fcntl(fd, F_GETFD);
    return JS_NewInt32(ctx, fl < 0 ? -1 : (fl & FD_CLOEXEC) ? 1 : 0);
}

static void posix_isweep_ctx_init(JSContext* ctx)
{
    JSValue g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__cloexec", JS_NewCFunction(ctx, posix_isweep_cloexec, "__cloexec", 1));
    JS_FreeValue(ctx, g);
}
#define ISWEEP_CTX_INIT posix_isweep_ctx_init

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define PX "const P = await import('dyna:posix');\n"
#define SY "const S = await import('dyna:sys');\n"

static const char* const cases[][2] = {
    { "pipe write read close", PX "const [r, w] = P.pipe(); if (__cloexec(r) === 1 && __cloexec(w) === 1) ok(); P.write(w, 'abc'); const b = new Uint8Array(3); if (P.read(r, b) === 3) ok(); P.close(r); P.close(w);\n" },
    { "open sets close-on-exec, dup2 clears it", PX "const fd = P.open('.obj/isweep-a.txt', P.O_RDWR | P.O_CREAT | P.O_TRUNC, 0o600); if (__cloexec(fd) === 1) ok(); const d = P.dup(fd); if (__cloexec(d) === 1) ok(); const k = P.dup2(fd, 60); if (__cloexec(k) === 0) ok(); P.close(k); P.close(d); P.close(fd);\n" },
    { "PosixError thrown and caught", PX "try { P.open('.obj/isweep-missing/x'); leak('no throw'); } catch (e) { if (e instanceof P.PosixError && e.code === 'ENOENT') ok(); else leak(e); }\n" },
    { "PosixError constructed", PX "const e = new P.PosixError(2, 'stat', '/x'); if (e.code === 'ENOENT' && e.path === '/x') ok();\n" },
    { "sleep slices", PX "if (P.sleep(45) === true) ok();\n" },
    { "signal handler runs", PX SY "await new Promise((res) => { P.signal(P.SIGUSR1, () => { P.signal(P.SIGUSR1, null); ok(); res(); }); P.kill(S.pid(), P.SIGUSR1); });\n" },
    { "read handler on a pipe", PX "const [r, w] = P.pipe(); await new Promise((res) => { P.setReadHandler(r, () => { P.setReadHandler(r, null); P.read(r, new Uint8Array(4)); ok(); res(); }); P.write(w, 'x'); }); P.close(r); P.close(w);\n" },
    { "valueOf detaching the buffer", PX "const [r, w] = P.pipe(); const ab = new ArrayBuffer(4); try { P.read(r, new Uint8Array(ab), { valueOf() { ab.transfer(); return 0; } }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } P.close(r); P.close(w);\n" },
    { "waitpid ECHILD", PX "try { P.waitpid(2147483646); leak('no throw'); } catch (e) { if (e.code === 'ECHILD' || e.code === 'ESRCH') ok(); else leak(e); }\n" },
    { "seek bigint and strerror", PX "const fd = P.open('.obj/isweep-b.txt', P.O_RDWR | P.O_CREAT | P.O_TRUNC, 0o600); P.write(fd, 'abcdef'); if (P.seek(fd, 2n) === 2n) ok(); if (P.strerror(2).length) ok(); P.close(fd);\n" },
    { "sys exit checks, unsetEnv, loopStats", SY "try { S.exit(256); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } S.setEnv('ISWEEP_X', '1'); S.unsetEnv('ISWEEP_X'); if (S.getEnv('ISWEEP_X') === undefined) ok(); if (S.loopStats().waits >= 0) ok();\n" },
    { "Exec with stdout to a pipe fd", PX SY "const [r, w] = P.pipe(); S.Exec('/bin/echo', ['hi'], { stdout: w, stderr: 'ignore' }); P.close(w); const b = new Uint8Array(8); if (P.read(r, b) === 3) ok(); P.close(r);\n" },
    { "Exec option errors", SY "try { S.Exec('/bin/echo', [], { stdout: 'nope' }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { S.Exec('/bin/echo', [], { input: 'x', stdin: 'inherit' }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "Spawn wait", SY "const p = new S.Spawn('/bin/echo', ['hi'], { stdout: 'ignore', stderr: 'ignore' }); const r = await p.wait(); if (r.code === 0) ok();\n" },
    { "Spawn wait resolving through a then getter", SY "const p = new S.Spawn('/bin/echo', ['hi'], { stdout: 'ignore', stderr: 'ignore' }); let seen = 0; Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { for (let i = 0; i < 40; i++) seen += i & 1; return undefined; } }); const r = await p.wait(); delete Object.prototype.then; if (r.code === 0 && seen > 0) ok();\n" },
    { "Spawn option errors", SY "try { new S.Spawn('/bin/echo', [], { stdout: 'nope' }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { new S.Spawn('/bin/echo', [], { stdin: -1 }); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },
    { "openAsBlob text", PX "const fd = P.open('.obj/isweep-a.txt', P.O_WRONLY | P.O_CREAT | P.O_TRUNC, 0o600); P.write(fd, 'blob'); P.close(fd); const F = await import('dyna:file'); const b = F.openAsBlob('.obj/isweep-a.txt'); await b.text().then((t) => { if (t === 'blob') ok(); else leak(t); }, leak);\n" },
    { "openAsBlob NUL path", "const F = await import('dyna:file'); try { F.openAsBlob('a\\0b'); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "Worker global identity", "if (typeof globalThis.Worker === 'function' && Worker.parent === null) ok();\n" },
};

static int oom_fails, oom_runs;

static int oom_once(const char* src, long n, long* used)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx;
    JSValue v, g;
    int rc;
    memset(&isw, 0, sizeof(isw));
    js_std_set_worker_new_context_func(isweep_new_ctx);
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    if (!ctx)
        return 3;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__isweep_leak", JS_NewCFunction(ctx, isweep_leak, "__isweep_leak", 1));
    JS_SetPropertyStr(ctx, g, "__isweep_ok", JS_NewCFunction(ctx, isweep_ok, "__isweep_ok", 0));
    JS_FreeValue(ctx, g);
    JS_SetHostPromiseRejectionTracker(rt, isweep_tracker, NULL);
    oomrt_fail_at = n ? n : LONG_MAX;
    v = JS_Eval(ctx, src, strlen(src), "<oomsweep>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v) ? 1 : 0;
    JS_FreeValue(ctx, v);
    if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    else if (js_std_loop(ctx))
        rc = 1;
    else if (JS_HasException(ctx))
        rc = 2;
    if (rc && getenv("OOM_VERBOSE")) {
        JSValue e = JS_GetException(ctx);
        const char* s = JS_ToCString(ctx, e);
        fprintf(stderr, "oom N=%ld rc=%d pending: %s\n", n, rc, s ? s : "?");
        if (s)
            JS_FreeCString(ctx, s);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_Throw(ctx, e);
    }
    if (used)
        *used = LONG_MAX - oomrt_fail_at;
    oomrt_fail_at = 0;
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}

static void oom_case(const char* name, const char* body)
{
    const char* only = getenv("ISWEEP_ONLY");
    long points = getenv("OOM_POINTS") ? atol(getenv("OOM_POINTS")) : 200, total = 0, step, n, stale = 0, crash = 0, ran = 0, failed = 0;
    size_t len = strlen(ISWEEP_PRE) + strlen(body) + 1;
    char* src;
    long firstbad = 0;
    int rc;
    double c0;
    if (only && !strstr(name, only))
        return;
    if (isweep_shard_skip())
        return;
    if (isweep_case_cached("o", name, body, 0))
        return;
    c0 = isweep_now_ms();
    src = malloc(len);
    if (!src)
        return;
    snprintf(src, len, "%s%s", ISWEEP_PRE, body);
    if (getenv("OOM_N")) {
        rc = isweep_oom_once(src, atol(getenv("OOM_N")), &total);
        printf("  oom [%s] N=%s rc=%d\n", name, getenv("OOM_N"), rc);
        free(src);
        return;
    }
    if (!getenv("ISWEEP_NOFORK") && isweep_write_src(src) != 0) {
        printf("  FAIL: [oom %s] cannot write %s\n", name, ISWEEP_SRC);
        oom_fails++;
        free(src);
        return;
    }
    rc = isweep_oom_run(src, 0, &total);
    if (rc != 0 || total <= 0) {
        printf("  FAIL: [oom %s] control run rc=%d allocations=%ld\n", name, rc, total);
        oom_fails++;
        free(src);
        isweep_timeline(ISWEEP_PROG, name, "oom fail", isweep_now_ms() - c0);
        return;
    }
    step = points > 0 && total > points ? total / points : 1;
    for (n = 1; n <= total; n += step) {
        rc = isweep_oom_run(src, n, NULL);
        oom_runs++;
        ran++;
        if (rc == 1)
            failed++;
        else if (rc == 2 || rc >= 3) {
            if (!firstbad)
                firstbad = n;
            if (rc == 2)
                stale++;
            else
                crash++;
            if (getenv("OOM_VERBOSE"))
                printf("  bad N=%ld rc=%d\n", n, rc);
            if (getenv("OOM_STOP"))
                break;
        }
    }
    free(src);
    if (stale || crash) {
        oom_fails++;
        printf("  FAIL: [oom %s] %ld runs over %ld allocations: %ld crashed, %ld left an exception pending (first N=%ld)\n", name, ran, total, crash, stale, firstbad);
    } else {
        printf("  ok: [oom %s] %ld runs over %ld allocations (step %ld), %ld failed cleanly\n", name, ran, total, step, failed);
    }
    if (stale || crash)
        isweep_case_done(0, "%ld crashed, %ld left an exception pending", crash, stale);
    else
        isweep_case_done(1, "%ld runs over %ld allocations (step %ld), %ld failed cleanly", ran, total, step, failed);
    isweep_timeline(ISWEEP_PROG, name, stale || crash ? "oom fail" : "oom ok", isweep_now_ms() - c0);
    fflush(stdout);
}

int main(int argc, char** argv)
{
    size_t i;
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int rc;
    rc = isweep_enter(argc, argv);
    if (rc != ISWEEP_PARENT)
        return rc;
    alarm(1200);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        isweep_case(cases[i][0], cases[i][1], max_n);
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            oom_case(cases[i][0], cases[i][1]);
    unlink(".obj/isweep-a.txt");
    unlink(".obj/isweep-b.txt");
    isweep_leave_workdir();
    rc = isweep_report("posix_isweep");
    printf("posix_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
