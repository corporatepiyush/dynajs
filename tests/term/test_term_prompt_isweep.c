// covers: c:src/modules/term/term-prompt.c c:src/core/prompt/pr-fuzzy.c c:src/core/prompt/pr-list.c c:src/core/prompt/pr-parse.c -- dyna:term prompt.List and prompt.fuzzy under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/term/test_term_isweep.c is the template): interrupt (tests/lib/dyn-isweep.h fires it once at poll N while option getters spin
// between argument conversions and while the core scans large lists) and oom (tests/lib/dyn-oomrt.h refuses allocation N once, about 200 points per case).
// Each run must end without a crash and, when it ends normally, with no exception left pending: the List constructor, setQuery, render and fuzzy all allocate
// on their error paths and keep the list unchanged on failure.
// Under a refused allocation any leak() call but a caught out-of-memory error fails the run, so a wrong success cannot hide a later one.
// Usage: test_term_prompt_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
// "... at every point" cases refuse every allocation (not a sample), "... at every late point" every one of the last LATE_POINTS (the driver module
// load, the write and the error construction); both call leak('unsound') when an error that did arrive lacks its message or code.
// Allocator pools are off: with them on the release engine hands out almost every block without asking the refusing allocator.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define TP "const P = (await import('dyna:term')).prompt;\n"
#define SPIN "for (let i = 0; i < 25; i++) s += i;"

#define SOUND "const sound = (f) => { let good = false; try { good = f(); } catch (x) {} if (!good) leak('unsound'); };\n"

#define LATE_POINTS 600

static const char* const cases[][2] = {
    { "List options with spinning getters", TP "let s = 0; const l = new P.List(['a', 'b', 'c'], { get hints() { " SPIN " return ['x', 'y', 'z']; }, get multiple() { " SPIN " return true; }, get wrap() { " SPIN " return true; }, get minSelected() { " SPIN " return 1; }, get maxSelected() { " SPIN " return 2; }, get disabled() { " SPIN " return [1]; } }); if (l.size === 3) ok();\n" },
    { "List labels with spinning getters", TP "let s = 0; const a = ['q', 'w', 'e']; for (let i = 0; i < 3; i++) Object.defineProperty(a, i, { get() { " SPIN " return 'item' + i; } }); const l = new P.List(a); if (l.size === 3) ok();\n" },
    { "List constructor with 5000 labels", TP "const l = new P.List(new Array(5000).fill('choice number')); if (l.size === 5000) ok();\n" },
    { "List setQuery over many items", TP "const l = new P.List(new Array(5000).fill('file-123.txt')); const n1 = l.setQuery('f1'); const n2 = l.setQuery('f12t'); const n3 = l.setQuery(''); if (n1 === 5000 && n2 === 5000 && n3 === 5000) ok();\n" },
    { "List setQuery incremental typing", TP "const l = new P.List(new Array(3000).fill('src/mod1/file.c')); let n = 0; for (const q of ['s', 'sr', 'src', 'src/', 'src/m', 'src/x']) n += l.setQuery(q); if (n === 15000) ok();\n" },
    { "List render with options getters", TP "let s = 0; const l = new P.List(['alpha', 'beta', 'gamma', 'delta'], { hints: ['1', '2', '3', '4'] }); l.setQuery('a'); const r = l.render(20, 3, { get highlight() { " SPIN " return true; }, get color() { " SPIN " return true; } }); if (Array.isArray(r.lines)) ok();\n" },
    { "List commands select accept result", TP "const l = new P.List(['a', 'b', 'c', 'd'], { multiple: true, minSelected: 1, maxSelected: 3 }); let n = 0; for (const c of ['down', 'toggle', 'down', 'toggle', 'pageDown', 'end', 'home', 'all', 'none', 'up']) n += l.command(c); l.select(2, true); l.goto(1); l.accept(); const r = l.result(); if (n >= 0 && r.length === 1) ok();\n" },
    { "List abandoned lists", TP "for (let i = 0; i < 6; i++) { const l = new P.List(['a' + i, 'b', 'c']); l.setQuery('a'); } ok();\n" },
    { "List misuse and validation", TP "let n = 0; for (const g of [() => P.List(['a']), () => new P.List('a'), () => new P.List(['a'], { bogus: 1 }), () => new P.List(['a'], { maxSelected: 0 }), () => new P.List([1]), () => P.List.prototype.setQuery.call({}, 'a'), () => new P.List(['a']).command('nope'), () => new P.List(['a']).render(0, 1), () => new P.List(['a']).select(5, true)]) { try { g(); } catch (e) { n++; } } if (n === 9) ok();\n" },
    { "fuzzy over large item arrays", TP "const r = P.fuzzy('d1e9', new Array(5000).fill('dir1/entry-9'), { limit: 50 }); if (r.length === 50) ok();\n" },
    { "fuzzy options with spinning getters", TP "let s = 0; const r = P.fuzzy('ab', ['abc', 'xab', 'a_b'], { get limit() { " SPIN " return 2; }, get positions() { " SPIN " return true; } }); if (r.length === 2) ok();\n" },
    { "fuzzy items with spinning getters", TP "let s = 0; const a = ['x', 'y']; Object.defineProperty(a, 0, { get() { " SPIN " return 'abc'; } }); Object.defineProperty(a, 1, { get() { " SPIN " return 'cab'; } }); const r = P.fuzzy('ab', a); if (r.length === 2) ok();\n" },
    { "fuzzy hostile query and items", TP "let n = 0; for (const g of [() => P.fuzzy({ toString() { leak('toString ran'); return 'a'; } }, ['a']), () => P.fuzzy('a', [{ toString() { leak('toString ran'); return 'a'; } }]), () => P.fuzzy('a'.repeat(300), ['a']), () => P.fuzzy('a', 'abc'), () => P.fuzzy('a', ['a'], { limit: -1 })]) { try { g(); } catch (e) { n++; } } if (n >= 3) ok();\n" },
    { "fuzzy long strings and wide characters", TP "const a = ['x'.repeat(5000) + 'needle', '\\u4e2d\\u6587\\u6587\\u4ef6', 'e\\u0301cole', 'ABC', 'abc']; const r = P.fuzzy('nd', a).length + P.fuzzy('\\u6587', a).length + P.fuzzy('Ab', a).length; if (r >= 0) ok();\n" },
    { "a11y settings and override", "const A = (await import('dyna:term')).a11y; let n = 0; const s = A.settings(); if (typeof s.enabled === 'boolean') n++; A.set(true); if (A.enabled() === true && A.settings().source === 'option') n++; A.set(null); try { A.set(1); } catch (e) { n++; } if (typeof A.color() === 'boolean') n++; if (n === 4) ok();\n" },
    { "a failed prompt write keeps its error code at every late point", SOUND "''.includes('a'); const T = await import('dyna:term'); const px = await import('dyna:posix'); px.dup2(1, 100); px.close(1); let e; try { await T.prompt.text({ message: 'm', a11y: true, output: 'stdout' }); leak('unsound'); } catch (x) { e = x; } px.dup2(100, 1); px.close(100); sound(() => !e || e.message === 'out of memory' || !e.message.includes('failed') || e.code === 'EBADF'); ok();\n" },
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

static long late_next(long n, long step, long total)
{
    long from = total - LATE_POINTS + 1;
    if (n >= from)
        return n + 1;
    return n + step > from ? from : n + step;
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
    for (n = 1; n <= total; n = strstr(name, "late point") ? late_next(n, step, total) : n + step) {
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
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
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
    rc = isweep_report("term_prompt_isweep");
    printf("term_prompt_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
