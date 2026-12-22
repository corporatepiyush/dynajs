// covers: c:src/modules/term/term-keys.c c:src/core/termkeys/termkeys.c c:src/core/termkeys/termkeys-csi.c c:src/core/termkeys/termkeys-keys.c c:src/core/termkeys/termkeys-enc.c -- dyna:term.keys under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/term/test_term_isweep.c is the template):
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N. dyna:term.keys has no polls of its own (every call is
//             bounded straight-line work), so the cases run JS getters that loop between argument conversions; a conversion that
//             swallows the interrupt (and goes on to use a half-built argument block or a freed string) lets JS run on and fails;
//  oom:       tests/lib/dyn-oomrt.h refuses allocation N once (about 200 points per case); each run must end without a crash and,
//             when it ends normally, with no exception left pending. The decoder state, its string and paste buffers, the event
//             arrays and objects, the interned name atoms and the Decoder class registration all allocate on their own error paths.
// Usage: test_tkk_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define TM "const T = await import('dyna:term'); const K = T.keys;\n"
#define SPIN "for (let i = 0; i < 25; i++) s += i;"

static const char* const cases[][2] = {
    { "parse every event kind", TM "const ev = K.parse('a\\x1b[1;5A\\x1b[97:65;2;65u\\x1b[<0;5;6M\\x1b[200~p\\x1b[201~\\x1b[I\\x1b[48;24;80;480;640t\\x1b[?62;4c\\x1b]5522;type=read:status=DONE\\x1b\\\\\\x1b]0;t\\x07\\x1bP>|v\\x1b\\\\\\x1b[999z\\x1b'); if (ev.length === 13) ok();\n" },
    { "parse options with spinning getters", TM "let s = 0; const ev = K.parse('\\x1b[200~xy\\x1b[201~', { get maxString() { " SPIN " return 64; }, get maxPaste() { " SPIN " return 64; }, get rawPaste() { " SPIN " return false; } }); if (ev.length === 1 && ev[0].text === 'xy') ok();\n" },
    { "paste truncation and overflow events", TM "const ev = K.parse('\\x1b[200~' + 'p'.repeat(60) + '\\x1b[201~\\x1b]0;' + 'x'.repeat(60) + '\\x07\\x1b_' + 'y'.repeat(60) + '\\x1b\\\\\\x1bP' + 'z'.repeat(60) + '\\x1b\\\\', { maxString: 16, maxPaste: 16 }); if (ev.length === 4 && ev[0].truncated && ev[1].type === 'overflow') ok();\n" },
    { "Decoder feed flush end reset close", TM "const d = new K.Decoder(); let n = 0; for (const c of ['\\x1b[1', ';5A', 'ab\\x1b[200~x', 'y\\x1b[201~']) n += d.feed(c).length; n += d.feed('\\x1b').length + d.flush().length + d.end().length; d.feed('\\x1b[1'); d.reset(); n += d.feed('z').length; d.expectCursorReport(true); n += d.feed('\\x1b[2;3R').length; d.close(); if (n === 7) ok(); try { d.feed('x'); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "Decoder with options and a big feed", TM "const d = new K.Decoder({ maxString: 1024, maxPaste: 1024 }); const b = new Uint8Array(4000).fill(0x61); let n = d.feed(b).length; n += d.feed('\\x1b[200~' + 'q'.repeat(3000) + '\\x1b[201~').length; d.close(); if (n === 4001) ok();\n" },
    { "Decoder abandoned without close", TM "for (let i = 0; i < 5; i++) { const d = new K.Decoder(); d.feed('\\x1b[200~' + 'x'.repeat(100)); } ok();\n" },
    { "encodeKey with spinning getters", TM "let s = 0; const r = K.encodeKey({ get key() { " SPIN " return 'a'; }, get mods() { " SPIN " return 4; } }, { get kitty() { " SPIN " return 1; }, get appCursor() { " SPIN " return false; } }); if (r === '\\x1b[97;5u') ok();\n" },
    { "encoders over every shape", TM "let n = 0; for (const o of [undefined, { kitty: 31 }, { modifyOtherKeys: 2 }, { appCursor: true, appKeypad: true }]) for (const k of ['a', 'up', 'f5', 'kp_enter', 'escape', 'left_shift', 'é']) for (const m of [0, 1, 4, 255]) { const x = K.encodeKey({ key: k, mods: m, action: 'press' }, o); if (x !== null) n += x.length; } n += K.encodeMouse({ action: 'wheel', button: 4, x: 3, y: 4, mods: 2 }).length + K.encodeFocus(true).length + K.encodeResize(24, 80, 640, 480).length + K.encodePaste('a\\x1bb').length; if (n > 200) ok();\n" },
    { "validation errors", TM "const f = [() => K.parse(5), () => K.parse('x', { maxString: 3 }), () => K.parse('x', { rawPaste: 1 }), () => new K.Decoder({ bogus: 1 }), () => K.encodeKey({}), () => K.encodeKey({ key: 'nope' }), () => K.encodeKey({ key: 'a', mods: 999 }), () => K.encodeMouse({ action: 'press', button: 0, x: 0, y: 0 }), () => K.encodeFocus(1), () => K.encodeResize(-1, 0), () => K.encodePaste(5)]; let n = 0; for (const g of f) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === f.length) ok();\n" },
    { "hostile valueOf is never called", TM "const h = { valueOf() { leak('valueOf ran'); return 1; }, toString() { leak('toString ran'); return '1'; } }; let n = 0; for (const g of [() => K.encodeResize(h, 1), () => K.encodePaste(h), () => K.parse(h), () => K.encodeKey({ key: h }), () => K.encodeKey({ key: 'a', mods: h }), () => new K.Decoder({ maxPaste: h })]) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === 6) ok();\n" },
    { "Decoder class misuse", TM "let n = 0; for (const g of [() => K.Decoder(), () => K.Decoder.prototype.feed.call({}, 'x'), () => new K.Decoder().feed(), () => new K.Decoder().feed(new Uint16Array(1))]) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError) n++; else leak(e); } } if (n === 4) ok();\n" },
    { "resizable buffer shrunk by a getter", TM "let rab, good = 0; try { rab = new ArrayBuffer(16, { maxByteLength: 32 }); } catch (e) { rab = null; } if (rab) { const u = new Uint8Array(rab).fill(0x41); const r = K.parse(u, { get maxPaste() { rab.resize(2); return 64; } }); if (r.length <= 16) good = 1; } else good = 1; if (good) ok();\n" },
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
    rc = isweep_report("tkk_isweep");
    printf("tkk_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
