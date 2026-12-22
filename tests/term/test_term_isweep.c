// covers: c:src/modules/term/term-module.c c:src/modules/term/term-ansi.c c:src/modules/term/term-vtparse.c c:src/core/vtparse/vtparse.c c:src/core/ansi/ansi-color.c c:src/core/ansi/ansi-ctl.c c:src/core/ansi/ansi-osc.c c:src/core/ansi/ansi-sanitize.c c:src/modules/term/term-lineedit.c c:src/core/lineedit/le-buf.c c:src/core/lineedit/le-cmd.c c:src/core/lineedit/le-hist.c c:src/core/lineedit/le-seg.c c:src/core/lineedit/le-view.c c:src/core/lineedit/le-vi.c -- dyna:term under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/posix/test_posix_isweep.c is the template):
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N. dyna:term.ansi and .vtparse have no polls of their own (every call is
//             bounded straight-line work), so those cases run JS getters that loop between argument conversions; a conversion that
//             swallows the interrupt (and goes on to use a half-built argument block or a freed string) lets JS run on and fails;
//             term.lineedit also polls every 1 MiB inside render and the history scans (cases with 3 MiB lines and 700 KB entries) and calls
//             JS from its complete callback and its option getters;
//  oom:       tests/lib/dyn-oomrt.h refuses allocation N once (about 200 points per case); each run must end without a crash and,
//             when it ends normally, with no exception left pending. The collector, the event arrays, the string results,
//             the Parser class registration and the tracked parser buffers all allocate on their own error paths.
// Usage: test_term_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
// "... at every point" cases refuse every allocation (not a sample): a hook held while a later option is read is lost at one point per editor, so the case
// builds several (the numbering of allocations drifts by a few between processes).
// Allocator pools are off: with them on the release engine hands out almost every block without asking the refusing allocator.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define TM "const T = await import('dyna:term'); const A = T.ansi, V = T.vtparse;\n"
#define TL "const L = (await import('dyna:term')).lineedit;\n"
#define SPIN "for (let i = 0; i < 25; i++) s += i;"

static const char* const cases[][2] = {
    { "sgr with spinning getters", TM "let s = 0; const st = { get fg() { " SPIN " return 3; }, get bold() { " SPIN " return true; }, get underline() { " SPIN " return 'curly'; } }; const r = A.sgr(st, { get depth() { " SPIN " return 8; } }); if (r === '\\x1b[0;1;4:3;33m') ok();\n" },
    { "paint text then getters", TM "let s = 0; const txt = ('t' + 'x').repeat(40); const r = A.paint(txt, { get fg() { " SPIN " return [1, 2, 3]; } }); if (r === '\\x1b[0;38;2;1;2;3m' + txt + '\\x1b[0m') ok();\n" },
    { "link with spinning id and schemes", TM "let s = 0; const r = A.link('label', 'x-my://a/b', { get id() { " SPIN " return 'k1'; }, get schemes() { " SPIN " return ['https', 'x-my']; } }); if (r === '\\x1b]8;id=k1;x-my://a/b\\x1b\\\\label\\x1b]8;;\\x1b\\\\') ok();\n" },
    { "hyperlink schemes array getters", TM "let s = 0; const sc = ['a']; Object.defineProperty(sc, 0, { get() { " SPIN " return 'https'; } }); if (A.hyperlink('https://x', { schemes: sc }).length > 8) ok();\n" },
    { "notify mark cwd clipboard", TM "const o = A.notify('b', { title: 't' }) + A.mark('done', { exitCode: 3 }) + A.cwd('/a b', 'h') + A.clipboard(new Uint8Array(100), 'p') + A.progress('normal', 5); if (o.length > 100) ok();\n" },
    { "cursor erase scroll mode strings", TM "let n = 0; for (let i = 1; i < 30; i++) n += A.cursorTo(i, i).length + A.cursorMove('up', i).length + A.scroll(-i).length + A.eraseChars(i).length; n += A.mode('altScreen', true).length + A.scrollRegion(2, 9).length + A.cursorShape('bar', true).length; if (n > 200) ok();\n" },
    { "downsample sweep", TM "let n = 0; for (let i = 0; i < 40; i++) n += A.downsample('#' + ((i * 6 + 100) & 255).toString(16).padStart(2, '0') + '8040', i & 1 ? 4 : 8); if (n > 100) ok();\n" },
    { "sanitize strip visible", TM "const t = 'a\\x1b[31mb\\x1b]0;t\\x07c\\n\\td\\x00\\x7f\\x85'.repeat(200); const x = A.sanitize(t).length + A.sanitize(t, { visible: true, keepNewlines: true }).length + A.strip(t).length + A.sanitize(t, { stripSequences: true }).length; if (x > 1000) ok();\n" },
    { "validation errors", TM "const f = [() => A.cursorTo(0, 1), () => A.cursorTo('1', 1), () => A.sgr({ bogus: 1 }), () => A.hyperlink('javascript:x'), () => A.notify('a\\x07'), () => A.clipboard(5), () => V.parse(5), () => V.parse('x', { maxOsc: 3 }), () => new V.Parser({ c1: 1 })]; let n = 0; for (const g of f) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === f.length) ok();\n" },
    { "hostile valueOf is never called", TM "const h = { valueOf() { leak('valueOf ran'); return 1; }, toString() { leak('toString ran'); return '1'; } }; let n = 0; for (const g of [() => A.cursorColumn(h), () => A.notify(h), () => A.sgr({ fg: h }), () => V.parse(h), () => V.parse('x', { maxOsc: h })]) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === 5) ok();\n" },
    { "parse every event kind", TM "const ev = V.parse('a\\x1b[1;38:2::1:2:3m\\x1b]8;;http://x\\x07\\x1bP1|d\\x1b\\\\\\x1b_a\\x1b\\\\\\x1b^p\\x1b\\\\\\x1bXs\\x1b\\\\\\x1b(0\\x07\\xc3\\xa9'); if (ev.length === 12) ok();\n" },
    { "parse options with spinning getters", TM "let s = 0; const ev = V.parse('\\x1b]0;t\\x07', { get maxOsc() { " SPIN " return 64; }, get maxApc() { " SPIN " return 64; }, get maxDcs() { " SPIN " return 64; }, get c1() { " SPIN " return false; } }); if (ev.length === 1 && ev[0].data === 't') ok();\n" },
    { "parse overflow events", TM "const ev = V.parse('\\x1b]0;' + 'x'.repeat(40) + '\\x07\\x1b[' + '1;'.repeat(40) + 'm\\x1bPq' + 'y'.repeat(40) + '\\x1b\\\\', { maxOsc: 16, maxApc: 16, maxDcs: 16 }); if (ev.filter((e) => e.type === 'overflow').length === 3) ok();\n" },
    { "Parser feed end reset close", TM "const p = new V.Parser(); let n = 0; for (const c of ['\\x1b[1', ';2H', 'ab\\x1b]0;t', 'l\\x07']) n += p.feed(c).length; n += p.end().length; p.feed('\\x1b[1'); p.reset(); n += p.feed('z').length; p.close(); if (n === 4) ok(); try { p.feed('x'); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "Parser with options and a big feed", TM "const p = new V.Parser({ maxOsc: 1024, maxDcs: 1024, c1: true }); const b = new Uint8Array(4000).fill(0x61); let n = p.feed(b).length; n += p.feed(new Uint8Array([0x9b, 0x31, 0x6d])).length; p.close(); if (n === 2) ok();\n" },
    { "Parser abandoned without close", TM "for (let i = 0; i < 5; i++) { const p = new V.Parser(); p.feed('\\x1b]0;' + 'x'.repeat(100)); } ok();\n" },
    { "Parser class misuse", TM "let n = 0; for (const g of [() => V.Parser(), () => V.Parser.prototype.feed.call({}, 'x'), () => new V.Parser().feed(), () => new V.Parser().feed(new Uint16Array(1))]) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError) n++; else leak(e); } } if (n === 4) ok();\n" },
    { "resizable buffer shrunk by a getter", TM "let rab, good = 0; try { rab = new ArrayBuffer(16, { maxByteLength: 32 }); } catch (e) { rab = null; } if (rab) { const u = new Uint8Array(rab).fill(0x41); const r = V.parse(u, { get maxOsc() { rab.resize(2); return 64; } }); if (r.length === 1 && r[0].text.length <= 16) good = 1; } else good = 1; if (good) ok();\n" },
    { "lineedit options with spinning getters", TL "let s = 0; const e = new L.Editor({ get maxBytes() { " SPIN " return 4096; }, get mask() { " SPIN " return '*'; }, history: { get max() { " SPIN " return 10; }, get dedupe() { " SPIN " return 'all'; } } }); e.insert('abc'); if (e.render(10).lines[0] === '***') ok();\n" },
    { "lineedit complete hook spinning and returning spinning getters", TL "let s = 0; const e = new L.Editor({ complete(b, a) { " SPIN " return { get replace() { " SPIN " return 1; }, get items() { " SPIN " return ['abc', 'abd']; } }; } }); e.insert('x'); e.key('tab'); e.key('tab'); if (e.value === 'ab' && e.render(20).completions.length === 2) ok();\n" },
    { "lineedit render of a 3 MiB line", TL "const e = new L.Editor({ maxBytes: 8 << 20 }); e.insert('ab'.repeat(1600000)); const r = e.render(80, { rows: 2 }); if (r.lines.length === 2 && r.rowCount > 40000) ok();\n" },
    { "lineedit prefix history scan over large entries", TL "const e = new L.Editor({ maxBytes: 4 << 20 }); const big = 'q'.repeat(700000); for (let i = 0; i < 6; i++) e.addHistory(big + i); e.set('zzz'); e.key('M-p'); if (e.value === 'zzz') ok();\n" },
    { "lineedit incremental search over large entries", TL "const e = new L.Editor({ maxBytes: 4 << 20 }); const big = 'q'.repeat(700000); for (let i = 0; i < 6; i++) e.addHistory(big + i); e.key('C-r'); e.insert('nomatch'); if (e.render(20).search.failing) ok();\n" },
    { "lineedit editing keys and history recall", TL "const e = new L.Editor({ history: { dedupe: 'consecutive' } }); for (const w of ['alpha beta', 'gamma']) { e.insert(w); e.take(); } e.key('up'); e.key('M-b'); e.key('C-k'); e.key('C-y'); e.key('C-_'); e.key('M-_'); e.key('M-u'); e.key('C-t'); const v = e.value; e.key('down'); if (v.length > 0 && e.value === '') ok();\n" },
    { "lineedit vi mode keys", TL "const e = new L.Editor({ mode: 'vi' }); e.insert('one two three'); e.key('esc'); for (const k of ['0', 'w', 'd', 'w', 'u', '$', 'x', 'p', 'i']) e.key(k); e.insert('!'); if (e.value.includes('!')) ok();\n" },
    { "lineedit abandoned and closed editors", TL "for (let i = 0; i < 6; i++) { const e = new L.Editor({ complete: () => ['a'] }); e.insert('x'); e.addHistory('h' + i); if (i % 2) e.close(); } ok();\n" },
    { "lineedit misuse", TL "let n = 0; for (const g of [() => L.Editor(), () => L.Editor.prototype.key.call({}, 'a'), () => new L.Editor().key('nope!'), () => new L.Editor({ maxBytes: 0 }), () => new L.Editor().render(0)]) { try { g(); } catch (e) { n++; } } if (n === 5) ok();\n" },
    { "lineedit complete hook with a later option unset at every point", TL "for (let i = 0; i < 6; i++) new L.Editor({ complete: () => ['a'] }); ok();\n" },
};

static int oom_fails, oom_runs;
static long poll_seen, poll_fire;

static int poll_count(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    return ++poll_seen == poll_fire;
}

static void inside_case(const char* name, const char* body, long fire, long floor)
{
    const char* only = getenv("ISWEEP_ONLY");
    JSRuntime* rt;
    JSContext* ctx;
    JSValue v, e;
    const char* msg = NULL;
    char* src;
    size_t len;
    int ok;
    if (only && !strstr(name, only))
        return;
    if (isweep_shard_skip())
        return;
    len = strlen(body) + 96;
    src = malloc(len);
    if (!src)
        return;
    snprintf(src, len, "const T = await import('dyna:term');\n%s", body);
    rt = JS_NewRuntime();
    js_std_set_worker_new_context_func(isweep_new_ctx);
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    v = js_std_await(ctx, JS_Eval(ctx, src, strlen(src), "<inside>", JS_EVAL_TYPE_MODULE));
    ok = !JS_IsException(v);
    JS_FreeValue(ctx, v);
    poll_seen = 0;
    poll_fire = fire;
    if (ok) {
        JS_SetInterruptHandler(rt, poll_count, NULL);
        v = JS_Eval(ctx, "run()", 5, "<run>", JS_EVAL_TYPE_GLOBAL);
        JS_SetInterruptHandler(rt, NULL, NULL);
        if (JS_IsException(v)) {
            e = JS_GetException(ctx);
            msg = JS_ToCString(ctx, e);
            if (!msg)
                JS_FreeValue(ctx, JS_GetException(ctx));
            ok = fire && msg && strstr(msg, "interrupted") && poll_seen == fire;
            JS_FreeValue(ctx, e);
        } else
            ok = !fire && poll_seen >= floor;
        JS_FreeValue(ctx, v);
    }
    if (ok)
        printf("  ok: [inside %s] %ld polls\n", name, poll_seen);
    else {
        oom_fails++;
        printf("  FAIL: [inside %s] polls=%ld fire=%ld floor=%ld threw=%s\n", name, poll_seen, fire, floor, msg ? msg : "no");
    }
    if (msg)
        JS_FreeCString(ctx, msg);
    free(src);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

static void inside_cases(void)
{
    inside_case("VtModel.feed erase", "const m = new T.grid.VtModel(4096, 1000), d = '\\x1b[2J'.repeat(24); globalThis.run = () => m.feed(d);\n", 3, 0);
    inside_case("VtModel.feed scroll", "const m = new T.grid.VtModel(4096, 1000), d = '\\x1b[999S'.repeat(24); globalThis.run = () => m.feed(d);\n", 3, 0);
    inside_case("VtModel.feed repeat", "const m = new T.grid.VtModel(4096, 1000), d = 'x' + '\\x1b[999999b'.repeat(40); globalThis.run = () => m.feed(d);\n", 3, 0);
    inside_case("VtModel.feed text", "const m = new T.grid.VtModel(1, 60000), d = 'y'.repeat(200000); m.feed('\\x1b[60000;1H'); globalThis.run = () => m.feed(d);\n", 3, 0);
    inside_case("format.table", "const c = 'x'.repeat(1 << 20), rows = [[c], [c], [c], [c], [c], [c], [c], [c]]; globalThis.run = () => T.format.table(rows);\n", 4, 0);
    inside_case("format.table a11y", "const rows = Array.from({ length: 6000 }, () => ['x'.repeat(100), 'y']); globalThis.run = () => T.format.table(rows, { a11y: true });\n", 10, 0);
    inside_case("format.tree", "const c = 'x'.repeat(1 << 20), root = Array.from({ length: 8 }, () => ({ label: c })); globalThis.run = () => T.format.tree(root);\n", 3, 0);
    inside_case("format.tree one label wrapped", "const root = { label: 'word '.repeat(600000) }; globalThis.run = () => T.format.tree(root, { width: 12, overflow: 'wrap' });\n", 3, 0);
    inside_case("format.wrap", "const s = 'word '.repeat(400000); globalThis.run = () => T.format.wrap(s, 20);\n", 3, 0);
    inside_case("format.wrap optimal", "const s = 'word '.repeat(400000); globalThis.run = () => T.format.wrap(s, 20, { algorithm: 'optimal' });\n", 3, 0);
    inside_case("format.box", "const s = 'word '.repeat(400000); globalThis.run = () => T.format.box(s, { width: 30 });\n", 3, 0);
    inside_case("format.markdown", "const s = 'para **b** `c` d\\n\\n'.repeat(60000); globalThis.run = () => T.format.markdown(s);\n", 3, 0);
    inside_case("layout.solve", "const root = { children: Array.from({ length: 100000 }, () => ({ width: { fill: 1 } })) }; globalThis.run = () => T.layout.solve(root, { x: 0, y: 0, width: 1000, height: 10 });\n", 0, 200);
}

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

int main(int argc, char** argv)
{
    size_t i;
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int rc;
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    rc = isweep_enter(argc, argv);
    if (rc != ISWEEP_PARENT)
        return rc;
    isw_fails += isweep_oom_selftest();
    alarm(1200);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        isweep_case(cases[i][0], cases[i][1], max_n);
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            oom_case(cases[i][0], cases[i][1]);
    isweep_leave_workdir();
    rc = isweep_report("term_isweep");
    isweep_leave_workdir();
    inside_cases();
    printf("term_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
