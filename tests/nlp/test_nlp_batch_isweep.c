// covers: c:src/modules/nlp/nlp-batch.c c:src/core/textk/textk-batch.c
// Rule 18 for Tokenizer.encodeBatchFull and encodeBatchFullOffload (a one-shot interrupt between rows, close() and overwritten inputs with a batch in flight: a missing tokenizer reference or
// a borrowed byte row is a sanitizer report here), the two sweeps of tests/nlp/test_nlp_isweep.c (its own target: that one runs near its alarm):
//  interrupt: fired once at poll N for every N; option and element getters run JS, so a native that swallows the uncatchable exception and goes on fails the case;
//  oom:       engine allocation N refused once (about 200 points per case): element strings, texts, result arrays and the result object. The textk
//             allocations are refused in tests/nlp/test_textk_batch.c.
// Usage: test_nlp_batch_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"




#define NSB "const N = await import('dyna:nlp'); const J = '{\"pre_tokenizer\":{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true},\"post_processor\":{\"type\":\"TemplateProcessing\",\"single\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}}],\"pair\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"B\",\"type_id\":1}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":1}}],\"special_tokens\":{\"[CLS]\":{\"id\":\"[CLS]\",\"ids\":[10],\"tokens\":[\"[CLS]\"]},\"[SEP]\":{\"id\":\"[SEP]\",\"ids\":[11],\"tokens\":[\"[SEP]\"]}}},\"decoder\":{\"type\":\"ByteLevel\"},\"model\":{\"type\":\"BPE\",\"vocab\":{\"a\":0,\"b\":1,\"c\":2,\"ab\":3,\"\xC4\xA0\":4,\"\xC4\xA0" "a\":5},\"merges\":[\"a b\",\"\xC4\xA0" " a\"]}}'; const tok = N.Tokenizer.fromJSON(new TextEncoder().encode(J));\n"

static const char* const cases[][2] = {
    { "batch full option and element getters run JS", NSB "let n = 0; const spin = () => { for (let i = 0; i < 50; i++) n++; }; const o = { get offsets() { spin(); return true; }, get padTo() { spin(); return 12; }, get maxLength() { spin(); return 8; } }; const p = ['ab', 'c a']; Object.defineProperty(p, 1, { get() { spin(); return 'c a'; } }); const inputs = ['ab c', p, new Uint8Array([97])]; Object.defineProperty(inputs, 0, { get() { spin(); return 'ab c'; } }); const b = tok.encodeBatchFull(inputs, o); if (b.rows === 3 && b.length === 12 && b.ids.length === 36 && b.attentionMask.length === 36 && b.typeIds.length === 36 && b.lengths.length === 3 && b.offsets.length === 72 && b.specialMask.length === 36) ok();\n" },
    { "batch full errors thrown and caught", NSB "const SENT = new Error('s'); try { tok.encodeBatchFull(['a', ['a']]); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { tok.encodeBatchFull(['a', ['a', 5]]); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { tok.encodeBatchFull(['a', new Uint8Array([255])]); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } try { tok.encodeBatchFull(['a'], { padding: false }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { tok.encodeBatchFull(new Array(17).fill('a'), { padTo: 16777216 }); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } try { tok.encodeBatchFull([new Proxy(['a', 'b'], { get(t, k) { if (k === '1') throw SENT; return t[k]; } })]); leak('no throw'); } catch (e) { if (e === SENT) ok(); else leak(e); } try { tok.encodeBatchFull(['a'], { get offsets() { throw SENT; } }); leak('no throw'); } catch (e) { if (e === SENT) ok(); else leak(e); }\n" },
    { "batch full pair getter reallocates the inputs", NSB "const inputs = ['a', null, 'b', 'c']; const p = ['a', 'b']; Object.defineProperty(p, 1, { get() { inputs.length = 2; for (let i = 0; i < 300; i++) inputs.push('c'); inputs[2] = 'ab c ab c'; inputs[3] = 'a'; return 'b'; } }); inputs[1] = p; const b = tok.encodeBatchFull(inputs, { addSpecialTokens: false }); if (b.rows === 4 && b.lengths[2] === tok.encode('ab c ab c', { addSpecialTokens: false }).length && b.lengths[2] > 2) ok();\n" },
    { "batch full interrupted between long rows", NSB "const E = new TextEncoder(); const mk = () => { const a = []; for (let i = 0; i < 6; i++) a.push(i % 3 === 0 ? E.encode('ab c '.repeat(1200)) : i % 3 === 1 ? 'c ab \\\u00e9 '.repeat(900) : ['a', 'c ab '.repeat(1200)]); return a; }; const o = { offsets: true, maxLength: 12 }; const eq = (x, y) => x.rows === y.rows && x.length === y.length && String(x.ids) === String(y.ids) && String(x.offsets) === String(y.offsets); const b = tok.encodeBatchFull(mk(), o); if (b.rows === 6 && b.length === 12) ok();\n" },
    { "batch full offload resolves", NSB "const E = new TextEncoder(); const mk = () => { const a = []; for (let i = 0; i < 6; i++) a.push(i % 3 === 0 ? E.encode('ab c '.repeat(1200)) : i % 3 === 1 ? 'c ab \\\u00e9 '.repeat(900) : ['a', 'c ab '.repeat(1200)]); return a; }; const o = { offsets: true, maxLength: 12 }; const eq = (x, y) => x.rows === y.rows && x.length === y.length && String(x.ids) === String(y.ids) && String(x.offsets) === String(y.offsets); const want = tok.encodeBatchFull(mk(), o); const b = await tok.encodeBatchFullOffload(mk(), o); if (eq(b, want)) ok(); const none = await tok.encodeBatchFullOffload([]); if (none.rows === 0) ok();\n" },
    { "batch full offload close and overwrite in flight", NSB "const E = new TextEncoder(); const mk = () => { const a = []; for (let i = 0; i < 6; i++) a.push(i % 3 === 0 ? E.encode('ab c '.repeat(1200)) : i % 3 === 1 ? 'c ab \\\u00e9 '.repeat(900) : ['a', 'c ab '.repeat(1200)]); return a; }; const o = { offsets: true, maxLength: 12 }; const eq = (x, y) => x.rows === y.rows && x.length === y.length && String(x.ids) === String(y.ids) && String(x.offsets) === String(y.offsets); const want = tok.encodeBatchFull(mk(), o); let t2 = N.Tokenizer.fromJSON(E.encode(J)); const inputs = mk(); const p = t2.encodeBatchFullOffload(inputs, o); t2.close(); t2 = null; for (const x of inputs) { if (x instanceof Uint8Array) x.fill(255); } inputs.length = 0; const noise = []; for (let i = 0; i < 64; i++) noise.push('z'.repeat(500) + i); if (eq(await p, want)) ok();\n" },
    { "batch full offload rejections", NSB "try { await tok.encodeBatchFullOffload(['a', ['a']]); leak('no rejection'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { await tok.encodeBatchFullOffload(['a', new Uint8Array([255])]); leak('no rejection'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } const SENT = new Error('s'); try { await tok.encodeBatchFullOffload(['a'], { get offsets() { throw SENT; } }); leak('no rejection'); } catch (e) { if (e === SENT) ok(); else leak(e); } try { await tok.encodeBatchFullOffload(new Array(17).fill('a'), { padTo: 16777216 }); leak('no rejection'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },
    { "batch full many rows", NSB "const inputs = []; for (let i = 0; i < 24; i++) inputs.push(i % 3 ? 'ab c ab' : ['a', 'bc ' + i]); const b = tok.encodeBatchFull(inputs, { padding: 'longest' }); if (b.rows === 24 && b.ids.length === 24 * b.length && b.offsets === undefined && b.specialMask === undefined) ok(); if (tok.encodeBatchFull([]).rows === 0) ok();\n" },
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
    rc = isweep_report("nlp_batch_isweep");
    printf("nlp_batch_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
