// covers: c:src/modules/term/term-grid.c c:src/modules/term/term-layout.c c:src/core/cellgrid/cg-grid.c c:src/core/cellgrid/cg-render.c c:src/core/cellgrid/cg-vt.c c:src/core/layout/ly-solve.c -- dyna:term grid and layout under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/term/test_term_isweep.c is the template): interrupt (tests/lib/dyn-isweep.h fires it once at poll N while JS getters spin between
// argument conversions) and oom (tests/lib/dyn-oomrt.h refuses allocation N once, about 200 points per case). Each run must end without a crash and,
// when it ends normally, with no exception left pending: grids, screens, models, render buffers, link tables, tree arrays and result objects all
// allocate on their own error paths. Usage: test_term_grid_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>).
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define TM "const T = await import('dyna:term'); const G = T.grid, L = T.layout;\n"
#define SPIN "for (let i = 0; i < 25; i++) s += i;"

static const char* const cases[][2] = {
    { "grid put with spinning style and link getters", TM "let s = 0; const g = new G.Grid(12, 3); const n = g.put(0, 0, 'ab\\u65e5\\u672c', { get fg() { " SPIN " return 3; }, get bold() { " SPIN " return true; } }, { get link() { " SPIN " return 'https://a.example/x'; }, get clip() { " SPIN " return { x: 0, y: 0, width: 12, height: 3 }; } }); if (n === 6 && g.cell(0, 0).link.uri === 'https://a.example/x') ok(); g.close();\n" },
    { "grid fill clear resize copy equals", TM "const g = new G.Grid(8, 4); g.fill({ x: 0, y: 0, width: 8, height: 2 }, '#', { bg: 2 }); g.put(0, 3, '\\u65e5x'); const c = g.copy(); g.clear({ bg: 1 }); g.resize(5, 2); const e = c.equals(g); if (e === false && c.rowText(3).startsWith('\\u65e5x')) ok(); g.close(); c.close();\n" },
    { "grid cell rowText and links", TM "const g = new G.Grid(6, 2); for (let i = 0; i < 20; i++) g.put(i % 5, i & 1, 'e\\u0301', null, { link: { uri: 'https://a.example/' + (i % 4), id: 'k' + (i % 3) } }); let n = 0; for (let x = 0; x < 6; x++) n += g.cell(x, 0).text.length + g.cell(x, 1).text.length; if (n > 5 && g.rowText(0).length > 0) ok();\n" },
    { "grid composite layers with spinning getters", TM "let s = 0; const a = new G.Grid(6, 2), b = new G.Grid(3, 1), c = new G.Grid(2, 2); a.put(0, 0, '......'); b.put(0, 0, 'B B'); c.put(0, 0, '\\u65e5'); a.composite([{ grid: b, x: 1, y: 0, get z() { " SPIN " return 2; } }, { grid: c, x: 3, y: 0, z: 1, opaque: true, src: { x: 0, y: 0, width: 2, height: 1 } }]); if (a.rowText(0).length >= 5) ok();\n" },
    { "screen render sequence with options", TM "let s = 0; const g = new G.Grid(30, 6), sc = new G.Screen(30, 6); let n = 0; for (let i = 0; i < 6; i++) { g.put(i * 3, i, 'x\\u65e5' + i, { fg: i, underline: 'curly' }, { link: 'https://a.example/' + i }); n += sc.render(g, { sync: true, repeat: true, erase: true, c0: true, profile: { depth: 8 }, get cursor() { " SPIN " return { x: i, y: i }; } }).length; } if (n > 100) ok();\n" },
    { "screen resize invalidate front", TM "const g = new G.Grid(10, 3), sc = new G.Screen(10, 3); g.put(0, 0, 'abc'); sc.render(g); sc.invalidate(); const f = sc.front(); sc.resize(4, 4); g.resize(4, 4); if (sc.render(g).length > 0 && f.rowText(0).startsWith('abc')) ok(); f.close();\n" },
    { "vtmodel feed grid cursor", TM "const m = new G.VtModel(20, 5); const bytes = new TextEncoder().encode('\\x1b[2;3H\\x1b[31;1mhi\\u65e5\\x1b[0m\\x1b]8;;https://a.example/\\x07x\\x1b]8;;\\x07\\x1b[1;1H\\x1b[2K\\x1b[1L\\x1b[1M\\n'.repeat(30)); m.feed(bytes); const g = m.grid(); const c = m.cursor; if (g.width === 20 && c.visible) ok(); g.close(); m.close();\n" },
    { "replay render into vtmodel", TM "const g = new G.Grid(16, 4), sc = new G.Screen(16, 4), m = new G.VtModel(16, 4); g.put(0, 0, 'h\\u00e9llo \\u65e5\\u672c', { fg: '#336699' }); g.put(2, 2, 'link', null, { link: 'https://a.example/' }); m.feed(new TextEncoder().encode(sc.render(g, { graphemes: true, sync: true }))); if (m.grid().cell(0, 0).text === 'h') ok();\n" },
    { "layout solve flat and nested", TM "let s = 0; const r = L.solve({ direction: 'column', border: true, gap: 1, children: [{ height: 3 }, { get height() { " SPIN " return { fill: 1 }; }, children: [{ width: { fill: 1 } }, { width: 10, border: ['left'] }, { width: { percent: 30 } }] }, { height: { ratio: [1, 4] } }] }, { width: 60, height: 20 }); if (r.children.length === 3 && r.children[1].children.length === 3) ok();\n" },
    { "layout many children", TM "const ch = []; for (let i = 0; i < 300; i++) ch.push({ width: { fill: 1 + (i & 3), max: i % 7 ? undefined : 9 } }); const r = L.solve({ justify: 'around', gap: 1, children: ch }, { width: 2000, height: 3 }); if (r.children.length === 300) ok();\n" },
    { "validation errors", TM "const f = [() => new G.Grid(-1, 1), () => new G.Grid(65535, 65535), () => new G.Grid(1, 1).put('0', 0, 'x'), () => new G.Grid(1, 1).put(0, 0, 'x', { bogus: 1 }), () => new G.Grid(1, 1).put(0, 0, 'x', null, { link: 'javascript:x' }), () => new G.Grid(1, 1).cell(5, 5), () => new G.Screen(2, 2).render(new G.Grid(3, 3)), () => new G.Screen(2, 2).render(new G.Grid(2, 2), { cursor: 'show' }), () => new G.VtModel(2, 2).feed(5), () => L.solve({ width: -1 }, { width: 1, height: 1 }), () => L.solve({ justify: 'x' }, { width: 1, height: 1 }), () => L.solve({}, { width: -1, height: 1 })]; let n = 0; for (const g of f) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === f.length) ok();\n" },
    { "hostile valueOf is never called", TM "const h = { valueOf() { leak('valueOf ran'); return 1; }, toString() { leak('toString ran'); return '1'; } }; const g = new G.Grid(2, 2); let n = 0; for (const f of [() => g.put(h, 0, 'x'), () => g.put(0, 0, h), () => g.fill(h), () => g.cell(h, 0), () => g.composite([h]), () => new G.Screen(2, 2).render(h), () => L.solve({ width: h }, { width: 1, height: 1 }), () => L.solve({}, { width: h, height: 1 })]) { try { f(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === 8) ok();\n" },
    { "closed objects and class misuse", TM "const g = new G.Grid(2, 2), s = new G.Screen(2, 2), m = new G.VtModel(2, 2); g.close(); s.close(); m.close(); let n = 0; for (const f of [() => g.put(0, 0, 'x'), () => s.render(new G.Grid(2, 2)), () => m.feed('x'), () => G.Grid(1, 1), () => G.Grid.prototype.put.call({}, 0, 0, 'x')]) { try { f(); leak('no throw'); } catch (e) { if (e instanceof TypeError) n++; else leak(e); } } if (n === 5) ok();\n" },
    { "grids abandoned without close", TM "for (let i = 0; i < 6; i++) { const g = new G.Grid(40, 10); g.put(0, 0, 'abandoned', null, { link: 'https://a.example/' }); const s = new G.Screen(40, 10); s.render(g); new G.VtModel(8, 8).feed('x'); } ok();\n" },
    { "resizable buffer shrunk by a getter", TM "let rab, good = 0; try { rab = new ArrayBuffer(16, { maxByteLength: 32 }); } catch (e) { rab = null; } if (rab) { const u = new Uint8Array(rab).fill(0x41); const m = new G.VtModel(40, 2); const g = new G.Grid(1, 1); g.put(0, 0, 'x', { get fg() { rab.resize(2); return 1; } }); m.feed(u); good = 1; } else good = 1; if (good) ok();\n" },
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
    rc = isweep_report("term_grid_isweep");
    printf("term_grid_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
