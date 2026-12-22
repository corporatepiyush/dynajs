// covers: c:src/modules/term/term-format.c c:src/core/termfmt/tf-table.c c:src/core/termfmt/tf-live.c c:src/core/termfmt/tf-md.c -- dyna:term format under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/term/test_term_isweep.c is the template): interrupt (tests/lib/dyn-isweep.h fires it once while option getters and row
// providers spin between reads) and oom (tests/lib/dyn-oomrt.h refuses allocation N once, about 200 points per case). Each run ends without a crash
// and, when it ends normally, with no exception left pending.
// Usage: test_term_format_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define TF "const F = (await import('dyna:term')).format;\n"
#define SPIN "for (let i = 0; i < 25; i++) s += i;"

static const char* const cases[][2] = {
    { "table options with spinning getters", TF "let s = 0; const o = { get head() { " SPIN " return ['a', 'b']; }, get border() { " SPIN " return 'unicode'; }, get width() { " SPIN " return 20; }, get overflow() { " SPIN " return 'wrap'; }, get a11y() { " SPIN " return false; }, get headStyle() { " SPIN " return { bold: true }; } }; const t = F.table([['x', 'a long cell that wraps']], o); if (t.includes('wraps')) ok();\n" },
    { "table cells with spinning getters", TF "let s = 0; const c = { get text() { " SPIN " return 'q'; }, get style() { " SPIN " return { fg: 1 }; } }; const row = [c, 2, 'z']; Object.defineProperty(row, 2, { get() { " SPIN " return 'zz'; } }); const t = F.table([row, row, row], { a11y: false, columns: [{ get width() { " SPIN " return 3; } }] }); if (t.includes('zz')) ok();\n" },
    { "table large input", TF "const rows = new Array(3000).fill(['alpha beta gamma', '\\u65e5\\u672c\\x1b[31m', 12345]); const t = F.table(rows, { width: 20, border: 'ascii', a11y: false }); if (t.length > 3000 * 20) ok();\n" },
    { "table virtual rows", TF "let s = 0; const t = F.table({ count: 1000, row: (i) => { " SPIN " return [i, 'r' + i, { text: 'st' + i, style: { underline: true } }]; } }, { offset: 5, limit: 40, head: ['a'], border: 'double' }); if (t.includes('r44')) ok();\n" },
    { "table a11y and errors", TF "let n = 0; if (F.table([['a']], { head: ['h'], a11y: true }) === '1. h: a\\n') n++; for (const g of [() => F.table([[{}]]), () => F.table([[true]]), () => F.table([['a']], { align: ['x'] }), () => F.table('x'), () => F.table([['a']], { columns: [{ minWidth: 3, maxWidth: 2 }] }), () => F.table({ count: 1, row: () => 1 }, { limit: 1 }), () => F.table([['a']], { head: [1] })]) { try { g(); } catch (e) { n++; } } if (n === 8) ok();\n" },
    { "progress bar paths", TF "let s = 0, n = 0; const out = []; const p = new F.ProgressBar({ get total() { " SPIN " return 9; }, get label() { " SPIN " return 'dl'; }, get a11y() { " SPIN " return false; }, write: (x) => { out.push(x); }, clock: () => n }); for (n = 0; n <= 9; n++) p.update(n); p.done(); const q = new F.ProgressBar({ total: 3, a11y: true, interval: 0 }); q.update(1); q.update(3); const r = new F.ProgressBar({ total: 3, native: true, a11y: false }); r.update(1); r.done(); if (out.length === 10) ok();\n" },
    { "spinner and status paths", TF "let n = 0; for (const a11y of [false, true]) { const sp = new F.Spinner({ text: 'w\\x1b[2J', a11y, interval: 0 }); sp.start(); sp.tick(); sp.tick(); sp.stop('end'); const st = new F.StatusLine({ a11y, width: 5 }); st.set('abcdefgh'); st.set('zz'); st.done(); n++; } try { new F.Spinner({ text: 1 }); } catch (e) { n++; } if (n === 3) ok();\n" },
    { "wrap box and tree with spinning getters", TF "let s = 0; const w = F.wrap('alpha beta gamma delta '.repeat(40), 11, { get align() { " SPIN " return 'justify'; }, get algorithm() { " SPIN " return 'optimal'; } }); const b = F.box('text here', { get title() { " SPIN " return 'T'; }, get width() { " SPIN " return 12; }, a11y: false }); const kids = new Array(200).fill('leaf'); Object.defineProperty(kids, 3, { get() { " SPIN " return 'x'; } }); const t = F.tree({ get label() { " SPIN " return 'root'; }, children: kids }, { a11y: false }); if (w.length > 5 && b.includes('text') && t.includes('leaf')) ok();\n" },
    { "tree deep and wrong shapes", TF "let n = 0; let d = 'x'; for (let i = 0; i < 60; i++) d = { label: 'n' + i, children: [d, 'y'] }; if (F.tree(d, { a11y: true }).includes('x')) n++; for (const g of [() => F.tree({ label: 1 }), () => F.tree({ label: 'a', children: [{}] }), () => F.tree(d, { maxDepth: 3 }), () => F.box('x', { width: 2 }), () => F.wrap('x', 0)]) { try { g(); } catch (e) { n++; } } if (n === 6) ok();\n" },
    { "markdown with spinning getters and every construct", TF "let s = 0; const doc = '# h *e* [l](http://x)\\n\\n> > q &amp; &#27;\\n\\n3. a\\n\\n```\\nc\\n```\\n\\n|a|\\n|-|\\n|1|\\n\\n![i](p) <ftp://y>  \\nz\\n---\\n'.repeat(12); const o = { get width() { " SPIN " return 24; }, get profile() { " SPIN " return { depth: 8 }; }, get a11y() { " SPIN " return false; }, get links() { " SPIN " return true; }, get ascii() { " SPIN " return false; } }; const t = F.markdown(doc, o); if (t.includes('\\x1b]8;;ftp://y') && t.includes('[image: i]')) ok();\n" },
    { "markdown a11y, large and refused arguments", TF "let n = 0; const big = 'para *x* [y](z)\\n\\n'.repeat(3000) + '|' + 'h|'.repeat(300) + '\\n|-|\\n|c|\\n'; if (F.markdown(big, { a11y: true }).includes('y (z)')) n++; for (const g of [() => F.markdown(1), () => F.markdown('a', { width: 0 }), () => F.markdown('a', { nope: 1 }), () => F.markdown('a', { links: 1 })]) { try { g(); } catch (e) { n++; } } if (n === 5) ok();\n" },
    { "abandoned live objects with closures", TF "for (let i = 0; i < 6; i++) { const b = new F.ProgressBar({ total: 2, a11y: false, write: () => b, clock: () => i }); b.update(1); const s = new F.Spinner({ write: () => s }); s.start(); } ok();\n" },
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
    rc = isweep_report("term_format_isweep");
    printf("term_format_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
