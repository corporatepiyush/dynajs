// covers: c:src/modules/unicode/unicode-module.c c:src/modules/unicode/unicode-args.c c:src/core/unicode-width/uw-text.c c:src/core/unicode-width/uw-seg.c
// Rule 18 for dyna:unicode, the two sweeps of tests/structures/test_structures_isweep.c:
//  interrupt: fired once at poll N for every N; width, count, graphemes, slice, truncate, pad and wrap poll every 1 MiB and run option getters and valueOf, so a native that swallows the uncatchable exception and goes on fails the case;
//  oom:       tests/lib/dyn-oomrt.h refuses allocation N once (about 200 points per case): the UTF-8 copy of a string, the SharedArrayBuffer copy, result strings and arrays, the pad and truncate buffers.
// Usage: test_unicode_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define U "const U = await import('dyna:unicode'); const E = new TextEncoder(); const L = 'ab cd '.repeat(190000);\n"

static const char* const cases[][2] = {
    { "width and count of strings and bytes", U "if (U.width('a\\u4e2d\\ud83d\\udc68\\u200d\\ud83d\\udc69\\u00e9') === 6) ok(); if (U.width(E.encode('\\u4e2d\\u6587abc')) === 7) ok(); if (U.width(L) === 1140000) ok(); if (U.countGraphemes(E.encode(L)) === 1140000) ok(); if (U.width(new SharedArrayBuffer(8)) === 0) ok();\n" },
    { "option getters and valueOf run JS", U "let n = 0; const spin = () => { for (let i = 0; i < 20; i++) n++; }; const o = { get ambiguous() { spin(); return { valueOf() { spin(); return 2; } }; }, get tabSize() { spin(); return { valueOf() { spin(); return 4; } }; }, get multiline() { spin(); return true; } }; if (U.width('\\u00e9\\ta\\nb', o) === 5) ok(); if (U.slice('\\u00e9abc', 1, 3, { get ambiguous() { spin(); return { valueOf() { spin(); return 2; } }; }, get tabSize() { spin(); return { valueOf() { spin(); return 4; } }; } }) === 'a') ok(); if (U.truncate('abcdefgh', { valueOf() { spin(); return 4; } }, { get position() { spin(); return 'middle'; }, get ellipsis() { spin(); return '.'; } }) === 'ab.h') ok(); if (U.pad('a', { valueOf() { spin(); return 3; } }, { get align() { spin(); return 'right'; }, get fill() { spin(); return '.'; } }) === '..a') ok(); if (U.wrap('ab cd', { valueOf() { spin(); return 2; } }, { get hard() { spin(); return true; } }).length === 2) ok();\n" },
    { "long text truncate pad slice", U "if (U.truncate(L, 10).length === 10) ok(); if (U.truncate(L, 10, { position: 'start' }).length === 10) ok(); if (U.pad(L, 1200000).length === 1200000) ok(); if (U.slice(L, 5, 10) === ' ab c') ok();\n" },
    { "long text wrap", U "if (U.wrap(L, 40, { trim: true }).length > 1000) ok(); if (U.wrap('x'.repeat(1100000), 1000, { hard: true }).length === 1100) ok();\n" },
    { "graphemes of a long text", U "if (U.graphemes('e\\u0301x\\ud83c\\uddef\\ud83c\\uddf5'.repeat(3000)).length === 9000) ok(); if (U.graphemes('ab'.repeat(60000)).length === 120000) ok();\n" },
    { "errors thrown and caught", U "const SENT = new Error('s'); let n = 0; const t = (f, cls) => { try { f(); leak('no throw'); } catch (e) { if (cls === null ? e === SENT : e instanceof cls) n++; else leak(e); } }; t(() => U.width(5), TypeError); t(() => U.width('a', { ambiguous: 3 }), RangeError); t(() => U.pad('a', 3, { fill: 'ab' }), RangeError); t(() => U.wrap('a', 0), RangeError); t(() => U.truncate('a', { valueOf() { throw SENT; } }), null); t(() => U.width('a', { get tabSize() { throw SENT; } }), null); t(() => U.slice('a', 0, 1, { get ambiguous() { throw SENT; } }), null); if (n === 7) ok();\n" },
    { "one cluster longer than the poll interval", U "const C = 'a' + '\\u0301'.repeat(1100000); if (U.width(C) === 1) ok(); if (U.countGraphemes(E.encode(C)) === 1) ok(); if (U.graphemes(C).length === 1) ok(); if (U.truncate(C, 5) === C) ok(); if (U.slice(C, 0, 1) === C) ok(); if (U.wrap(C, 3, { hard: true }).length === 1) ok(); if (U.pad('x', 3, { fill: C }).length === 1 + 2 * C.length) ok();\n" },
    { "typed array views of every kind", U "const b = E.encode('\\u4e2d\\u6587ab'); const ab = b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength); const sab = new SharedArrayBuffer(b.length); new Uint8Array(sab).set(b); if (U.width(b) === 6 && U.width(ab) === 6 && U.width(sab) === 6 && U.width(new DataView(ab)) === 6 && U.width(new Int8Array(ab)) === 6) ok(); try { U.width(new Uint16Array(4)); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "engine String width, graphemes, wrapAnsi and pad seams", U "const s = '\\u001b[1m' + '\\u4e2d\\ud83d\\ude00'.repeat(400) + '\\u001b[0m'; if (s.displayWidth() === 1600) ok(); if (s.slice(4, -4).displayWidth({ get ambiguousAsWide() { return true; } }) === 1600) ok(); if (s.graphemes().length === 808) ok(); if (s.wrapAnsi(10, { hard: true }).length > 1208) ok(); if (U.pad('\\u0903a', 9, { fill: 'e\\u0301', align: 'right' }).length === 18) ok();\n" },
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
    isweep_leave_workdir();
    rc = isweep_report("unicode_isweep");
    printf("unicode_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
