// covers: c:src/modules/term/term-image.c c:src/core/image-cells/ic-kitty.c c:src/core/image-cells/ic-quant.c c:src/core/image-cells/ic-sixel.c c:src/core/image-cells/ic-cells.c c:src/core/image-cells/ic-iterm.c c:src/core/image-cells/ic-diac.c -- dyna:term image encoders under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/term/test_term_grid_isweep.c is the template): interrupt (tests/lib/dyn-isweep.h fires it once at poll N while JS getters spin between
// argument conversions) and oom (tests/lib/dyn-oomrt.h refuses allocation N once, about 200 points per case). Each run must end without a crash and,
// when it ends normally, with no exception left pending: the quantiser tables, indexed images, band buffers, cell grids, base64 chunks and the
// offloaded job copies all allocate on their own error paths. Usage: test_term_image_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>).
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define TM "const T = await import('dyna:term'); const I = T.image, K = I.kitty;\n"
#define SPIN "for (let i = 0; i < 25; i++) s += i;"
#define PIX(n) "const px = new Uint8Array(" #n " * " #n " * 4); for (let i = 0; i < px.length; i++) px[i] = (i * 37 + (i >> 5)) & 255; const im = { width: " #n ", height: " #n ", data: px };\n"

static const char* const cases[][2] = {
    { "sixel median with spinning option getters", TM PIX(24) "let s = 0; const r = I.sixel({ width: 24, height: 24, get data() { " SPIN " return px; } }, { get colors() { " SPIN " return 32; }, get dither() { " SPIN " return 'floyd'; }, get background() { " SPIN " return [1, 2, 3]; } }); if (r.startsWith('\\x1bP') && r.endsWith('\\x1b\\\\')) ok();\n" },
    { "sixel exact palette fast path", TM "const px = new Uint8Array(16 * 16 * 3); for (let i = 0; i < 256; i++) { px[i * 3] = i & 3; px[i * 3 + 1] = (i >> 2) & 3; px[i * 3 + 2] = (i >> 4) & 3; } const r = I.sixel({ width: 16, height: 16, data: px, format: 'rgb' }); if (r.length > 100) ok();\n" },
    { "sixel fixed palette ordered and floyd", TM PIX(20) "const a = I.sixel(im, { method: 'fixed', dither: 'ordered', colors: 64 }), b = I.sixel(im, { method: 'fixed', dither: 'floyd', colors: 8 }); if (a.length > 50 && b.length > 50) ok();\n" },
    { "sixel with transparency", TM "const px = new Uint8Array(10 * 14 * 4); for (let i = 0; i < px.length; i++) px[i] = i % 4 === 3 ? (i & 8 ? 0 : 255) : (i * 11) & 255; const r = I.sixel({ width: 10, height: 14, data: px }, { alphaCutoff: 100 }); if (r.startsWith('\\x1bP0;1;0q')) ok();\n" },
    { "cells half quadrant braille", TM PIX(16) "let s = 0; let n = 0; for (const mode of ['half', 'quadrant', 'braille']) n += I.cells(im, { mode, columns: 5, get profile() { " SPIN " return { depth: 8 }; } }).length; if (n > 50) ok();\n" },
    { "cells background and 16 colours", TM PIX(12) "const a = I.cells(im, { background: [9, 9, 9], profile: { depth: 4 } }), b = I.cells(im, { profile: { depth: 0 } }); if (a.length > 20 && b.length > 5) ok();\n" },
    { "kitty transmit chunked", TM "let s = 0; const d = new Uint8Array(70000).fill(7); const r = K.transmit(d, { width: 100, height: 175, get id() { " SPIN " return 5; }, get display() { " SPIN " return { columns: 4, get z() { " SPIN " return 1; } }; } }); if (r.split('\\x1b_G').length > 20) ok();\n" },
    { "kitty frame and animate and compose", TM "const f = K.frame(new Uint8Array(16), { width: 2, height: 2, id: 3, edit: 2, gap: 40 }); const a = K.animate({ id: 3, state: 'loop', loops: 2 }); const c = K.compose({ id: 3, from: 1, to: 2, width: 2, height: 2 }); if (f.length && a.length && c.length) ok();\n" },
    { "kitty place remove query placeholders", TM "let n = 0; n += K.place({ id: 2, columns: 3, rows: 2 }).length; n += K.remove({ what: 'I', id: 2 }).length; n += K.query({ id: 9 }).length; n += K.placeholders({ id: 70000, placement: 3, columns: 40, rows: 12 }).length; if (n > 500) ok();\n" },
    { "kitty file medium", TM "const r = K.transmit('/var/some/日本.png', { format: 'png', medium: 'file', size: 100, offset: 4 }); if (r.startsWith('\\x1b_Ga=t')) ok();\n" },
    { "kitty compress and parseReply", TM "const d = new Uint8Array(9000); const r = K.transmit(d, { width: 50, height: 45, compress: true }); const p = K.parseReply('\\x1b_Gi=3,I=4,e=f,r=1;ENOENT:gone\\x1b\\\\'); const q = K.parseReply(new Uint8Array([71, 105, 61, 53, 59, 79, 75])); if (r.includes('o=z') && p.code === 'ENOENT' && p.keys.r === '1' && q.id === 5) ok();\n" },
    { "iterm2 inline png", TM "const p = new Uint8Array(30000); p.set([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 13, 0x49, 0x48, 0x44, 0x52, 0, 0, 0, 4, 0, 0, 0, 4, 8, 6]); let s = 0; const r = I.iterm2(p, { get name() { " SPIN " return 'a.png'; }, width: '50%', terminator: 'st' }); const i = I.info(p); if (r.length > 30000 && i.width === 4) ok();\n" },
    { "offloaded sixel and cells", TM "const { offload } = await import('dyna:async'); const px = new Uint8Array(16 * 16 * 4); for (let i = 0; i < px.length; i++) px[i] = (i * 29) & 255; const im = { width: 16, height: 16, data: px }; const [a, b, c] = await Promise.all([offload(I.sixel, im, { dither: 'floyd' }), offload(I.cells, im, { mode: 'braille', columns: 30 }), offload(K.transmit, px, { width: 16, height: 16 })]); if (a.length > 1000 && b.length > 100 && c.length > 1000) ok();\n" },
    { "validation errors", TM "const px = new Uint8Array(16); const f = [() => I.sixel(), () => I.sixel({ width: 0, height: 1, data: px }), () => I.sixel({ width: 2, height: 2, data: px }, { colors: 1 }), () => I.sixel({ width: 2, height: 2, data: new Uint8Array(3) }), () => I.cells({ width: 2, height: 2, data: px }, { mode: 'x' }), () => I.iterm2(px), () => I.info(px), () => K.transmit(px, { width: 2, height: 2, id: 1, number: 1 }), () => K.remove({ what: 'i' }), () => K.place({}), () => K.placeholders({ id: 1, columns: 0, rows: 1 }), () => K.query({}), () => K.animate({ id: 1 })]; let n = 0; for (const g of f) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === f.length) ok();\n" },
    { "hostile valueOf is never called", TM "const h = { valueOf() { leak('valueOf ran'); return 1; }, toString() { leak('toString ran'); return '1'; } }; const px = new Uint8Array(16); let n = 0; for (const f of [() => I.sixel(h), () => I.sixel({ width: h, height: 1, data: px }), () => I.sixel({ width: 2, height: 2, data: px }, { colors: h }), () => I.cells({ width: 2, height: 2, data: px }, { columns: h }), () => I.iterm2(h), () => K.transmit(px, { width: 2, height: 2, id: h }), () => K.place({ id: h }), () => K.remove({ what: h })]) { try { f(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === 8) ok();\n" },
    { "resizable buffer shrunk by a getter", TM "let rab; try { rab = new ArrayBuffer(64, { maxByteLength: 128 }); } catch (e) { rab = null; } if (rab) { const u = new Uint8Array(rab).fill(7); try { I.sixel({ width: 4, height: 4, data: u, get format() { rab.resize(8); return 'rgba'; } }); } catch (e) { if (!(e instanceof RangeError || e instanceof TypeError)) leak(e); } } ok();\n" },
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
    rc = isweep_report("term_image_isweep");
    printf("term_image_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
