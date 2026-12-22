// covers: c:src/modules/term/term-tty.c c:src/core/tty/tty-modes.c c:src/core/tty/tty-probe.c c:src/core/tty/tty-raw.c c:src/core/tty/tty-guard.c c:src/core/tty/tty-watch.c -- dyna:term.tty under a one-shot interrupt and failing allocations
// Same two sweeps as tests/term/test_tkk_isweep.c on a real pty: the parent opens a pty, drains its master on a thread (output must never back up
// into a child's close()) and exports the slave path as TTY_ISWEEP_PATH; every sweep run is a fresh child that opens that path.
//  interrupt: spinning getters between the native calls and awaits across open/raw/enter/leave/probe/write/close; a conversion that swallows the
//             one-shot interrupt and goes on, or a settled promise that lets JS run after it, fails the run;
//  oom:       every allocation point of the same cases (decoder, event cache, queues, promise capabilities, resource shell, timers) is refused once;
//             the run must end without a crash and, when it ends normally, with no exception left pending.
// Under a refused allocation any leak() call but a caught out-of-memory error fails the run, so a wrong success cannot hide a later one.
// Usage: test_tty_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
// "... at every point" cases refuse every allocation (not a sample) and call leak('unsound') when an error that did arrive lacks its message or code.
// Allocator pools are off: with them on the release engine hands out almost every block without asking the refusing allocator.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define TM "const T = await import('dyna:term'); const S = await import('dyna:sys'); const tty = T.tty; const P = S.getEnv('TTY_ISWEEP_PATH');\n"
#define SPIN "for (let i = 0; i < 25; i++) s += i;"

#define SOUND "const sound = (f) => { let good = false; try { good = f(); } catch (x) {} if (!good) leak('unsound'); };\n"

static const char* const cases[][2] = {
    { "open raw enter leave close", TM "const x = tty.open({ path: P }); x.raw(); await x.enter(['alt', 'paste', 'focus', 'mouse', 'kitty'], { kitty: 5 }); await x.leave(['paste']); await x.leave(); x.raw(false); x.close(); if (x.closed) ok();\n" },
    { "open options with spinning getters", TM "let s = 0; const x = tty.open({ get path() { " SPIN " return P; }, get escapeMs() { " SPIN " return 5; }, get maxPaste() { " SPIN " return 4096; }, get maxString() { " SPIN " return 4096; }, get rawPaste() { " SPIN " return false; }, get isig() { " SPIN " return false; }, get guardian() { " SPIN " return false; }, get maxWrite() { " SPIN " return 1 << 20; } }); x.close(); ok();\n" },
    { "enter options and probe options with spinning getters", TM "let s = 0; const x = tty.open({ path: P, guardian: false }); x.raw(); await x.enter(['kitty', 'mouse'], { get kitty() { " SPIN " return 7; } }); const c = await x.probe({ get timeoutMs() { " SPIN " return 1; } }); await x.leave(); x.close(); if (c.complete === false) ok();\n" },
    { "probe times out with everything unknown", TM "const x = tty.open({ path: P, guardian: false }); x.raw(); const c = await x.probe({ timeoutMs: 1 }); x.close(); if (c.complete === false && c.version === null && c.kittyFlags === null && c.modes.paste === false) ok();\n" },
    { "write strings and bytes", TM "const x = tty.open({ path: P, guardian: false }); x.raw(); await x.write('hello'); await x.write(new Uint8Array([1, 2, 3])); await x.write('\\u00e9\\0'); await x.write(''); x.close(); ok();\n" },
    { "pending next settles done on close", TM "const x = tty.open({ path: P, guardian: false }); x.raw(); const n = x.next(); x.close(); const r = await n; if (r.done) ok();\n" },
    { "pending read settles 0 on close", TM "const x = tty.open({ path: P, guardian: false }); x.raw(); const r = x.read(new Uint8Array(16)); x.close(); if (await r === 0) ok();\n" },
    { "pending probe is rejected by close", TM "const x = tty.open({ path: P, guardian: false }); x.raw(); const p = x.probe({ timeoutMs: 5000 }); x.close(); try { await p; leak('no reject'); } catch (e) { if (e.code === 'ECANCELED' || e.code === 'ENOMEM') ok(); else leak(e); }\n" },
    { "abandoned Ttys without close", TM "for (let i = 0; i < 3; i++) { const x = tty.open({ path: P, guardian: false }); x.raw(); await x.enter(['paste']); } ok();\n" },
    { "validation errors", TM "const x = tty.open({ path: P, guardian: false }); x.raw(); const f = [() => tty.open(5), () => tty.open({ nope: 1 }), () => tty.open({ escapeMs: 1001 }), () => tty.open({ path: '/dev/null' }), () => x.enter('alt'), () => x.enter(['nope']), () => x.enter(['alt'], { kitty: 99 }), () => x.leave(5), () => x.probe({ timeoutMs: 0 }), () => x.raw(1), () => x.read(new Uint16Array(1)), () => x.write(5)]; let n = 0; for (const g of f) { try { await g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError || e instanceof Error) n++; else leak(e); } } x.close(); if (n === f.length) ok();\n" },
    { "hostile valueOf is never called", TM "const h = { valueOf() { leak('valueOf ran'); return 1; }, toString() { leak('toString ran'); return '1'; } }; const x = tty.open({ path: P, guardian: false }); x.raw(); let n = 0; for (const g of [() => tty.open({ escapeMs: h }), () => tty.open({ path: h }), () => x.enter([h]), () => x.enter(['kitty'], { kitty: h }), () => x.probe({ timeoutMs: h }), () => x.write(h), () => x.read(h)]) { try { await g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } x.close(); if (n === 7) ok();\n" },
    { "Tty class misuse", TM "let n = 0; for (const g of [() => new tty.Tty(), () => tty.Tty(), () => tty.Tty.prototype.next.call({}), () => Object.getOwnPropertyDescriptor(tty.Tty.prototype, 'rows').get.call({})]) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError) n++; else leak(e); } } if (n === 4) ok();\n" },
    { "resize getters and closed state", TM "const x = tty.open({ path: P, guardian: false }); const r = [x.rows, x.cols, x.pixelWidth, x.pixelHeight, x.closed, x.isRaw, x.guarded, x.modes.length]; x.close(); if (r.length === 8 && x.closed) ok();\n" },
    { "thrown tty errors keep message and code at every point", TM SOUND "''.includes('a'); for (let i = 0; i < 6; i++) { let e; try { tty.open({ path: '/dev/null' }); leak('unsound'); } catch (x) { e = x; } sound(() => !e || e.message === 'out of memory' || (e.message.includes('terminal') && e.code === 'ENOTTY')); } ok();\n" },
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
    if (isw.pre_leaks) {
        if (getenv("OOM_VERBOSE"))
            fprintf(stderr, "oom N=%ld leak: %s\n", n, isw.leak_what);
        rc = 3;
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
    step = points > 0 && total > points && !strstr(name, "every point") ? total / points : 1;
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


static void* drain_main(void* arg)
{
    int m = (int)(intptr_t)arg;
    uint8_t buf[4096];
    for (;;) {
        struct pollfd p;
        p.fd = m;
        p.events = POLLIN;
        p.revents = 0;
        if (poll(&p, 1, 200) > 0 && (p.revents & POLLIN)) {
            if (read(m, buf, sizeof buf) < 0 && errno != EAGAIN && errno != EINTR)
                usleep(1000);
        } else if (p.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            usleep(1000);
        }
    }
    return NULL;
}

static int open_pty(void)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY), s;
    char* nm;
    pthread_t th;
    if (m < 0 || grantpt(m) != 0 || unlockpt(m) != 0)
        return -1;
    nm = ptsname(m);
    if (!nm)
        return -1;
    s = open(nm, O_RDWR | O_NOCTTY);
    if (s < 0)
        return -1;
    (void)fcntl(m, F_SETFD, FD_CLOEXEC);
    (void)fcntl(s, F_SETFD, FD_CLOEXEC);
    setenv("TTY_ISWEEP_PATH", nm, 1);
    if (pthread_create(&th, NULL, drain_main, (void*)(intptr_t)m) != 0)
        return -1;
    (void)pthread_detach(th);
    return 0;
}

int main(int argc, char** argv)
{
    size_t i;
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int rc;
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    if (!(argc > 1 && !strcmp(argv[1], "--isweep-child")) && !getenv("TTY_ISWEEP_PATH") && open_pty() != 0) {
        printf("FAIL: cannot open a pty\n");
        return 1;
    }
    rc = isweep_enter(argc, argv);
    if (rc != ISWEEP_PARENT)
        return rc;
    alarm(1500);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        isweep_case(cases[i][0], cases[i][1], max_n);
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            oom_case(cases[i][0], cases[i][1]);
    isweep_leave_workdir();
    rc = isweep_report("tty_isweep");
    printf("tty_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
