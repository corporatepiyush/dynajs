// covers: c:src/modules/nlp/nlp-module.c c:src/modules/nlp/nlp-async.c c:src/modules/nlp/nlp-hf.c
// Rule 18 for dyna:nlp, the two sweeps of tests/posix/test_posix_isweep.c (the template) for every case:
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N; the option getters and array reads of the Tokenizer methods
//             run JS, so a native that swallows the uncatchable exception and goes on fails the case;
//  oom:       tests/lib/dyn-oomrt.h refuses engine allocation N once (about 200 points per case): string and typed-array creation, promise
//             capabilities and class setup; each run ends without a crash and without a pending exception. The textk allocations themselves are
//             refused in tests/nlp/test_textk_core.c (oom sweep over parse and encode) and in src/fuzz/fuzz_textk.c.
// Usage: test_nlp_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define NS "const N = await import('dyna:nlp'); const enc = new TextEncoder(); let L = ''; for (let i = 0; i < 256; i++) L += btoa(String.fromCharCode(i)) + ' ' + i + '\\n'; L += btoa('ab') + ' 256\\n' + btoa('bc') + ' 257\\n'; const tok = N.Tokenizer.fromTiktoken(enc.encode(L), { special: { '<|e|>': 300 } });\n"

#define NSH "const N = await import('dyna:nlp'); const J = '{\"added_tokens\":[{\"id\":0,\"content\":\"[UNK]\",\"special\":true},{\"id\":1,\"content\":\"[CLS]\",\"special\":true},{\"id\":2,\"content\":\"[SEP]\",\"special\":true}],\"normalizer\":{\"type\":\"BertNormalizer\",\"clean_text\":true,\"handle_chinese_chars\":true,\"strip_accents\":null,\"lowercase\":true},\"pre_tokenizer\":{\"type\":\"BertPreTokenizer\"},\"post_processor\":{\"type\":\"TemplateProcessing\",\"single\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}}],\"pair\":[],\"special_tokens\":{\"[CLS]\":{\"id\":\"[CLS]\",\"ids\":[1],\"tokens\":[\"[CLS]\"]},\"[SEP]\":{\"id\":\"[SEP]\",\"ids\":[2],\"tokens\":[\"[SEP]\"]}}},\"decoder\":{\"type\":\"WordPiece\",\"prefix\":\"##\",\"cleanup\":true},\"model\":{\"type\":\"WordPiece\",\"unk_token\":\"[UNK]\",\"continuing_subword_prefix\":\"##\",\"max_input_chars_per_word\":100,\"vocab\":{\"[UNK]\":0,\"[CLS]\":1,\"[SEP]\":2,\"a\":3,\"b\":4,\"##b\":5,\"ab\":6,\",\":7}}}'; const tok = N.Tokenizer.fromJSON(new TextEncoder().encode(J));\n"

#define NSB "const N = await import('dyna:nlp'); const J = '{\"pre_tokenizer\":{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true},\"post_processor\":{\"type\":\"TemplateProcessing\",\"single\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}}],\"pair\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"B\",\"type_id\":1}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":1}}],\"special_tokens\":{\"[CLS]\":{\"id\":\"[CLS]\",\"ids\":[10],\"tokens\":[\"[CLS]\"]},\"[SEP]\":{\"id\":\"[SEP]\",\"ids\":[11],\"tokens\":[\"[SEP]\"]}}},\"decoder\":{\"type\":\"ByteLevel\"},\"model\":{\"type\":\"BPE\",\"vocab\":{\"a\":0,\"b\":1,\"c\":2,\"ab\":3,\"\xC4\xA0\":4,\"\xC4\xA0" "a\":5},\"merges\":[\"a b\",\"\xC4\xA0" " a\"]}}'; const tok = N.Tokenizer.fromJSON(new TextEncoder().encode(J));\n"

static const char* const cases[][2] = {
    { "json bpe bytelevel pair", NSB "const f = tok.encodeFull('ab c', { pair: 'a b' }); if (f.ids.length === 10 && f.typeIds[f.typeIds.length - 1] === 1) ok(); if (tok.encode('ab', { pair: 'c' }).length === 7) ok(); let n = 0; const o = { get pair() { for (let i = 0; i < 50; i++) n++; return 'c'; }, get maxLength() { n++; return 6; } }; if (tok.encode('ab c', o).length === 6) ok(); if (tok.decode([5, 1]) === ' ab') ok(); try { tok.encode('a', { pair: 5 }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "json encode count encodeFull decode", NSH "if (tok.encode('ab, A').length === 5) ok(); if (tok.count('ab') === 3) ok(); const f = tok.encodeFull('AB b'); if (f.ids.length === 4 && f.offsets[2] === 0) ok(); if (tok.decode(tok.encode('ab , b')) === 'ab, b') ok(); if (tok.decodeBytes([6, 7]).length === 3) ok();\n" },
    { "json option getters run JS", NSH "let n = 0; const o = { get addSpecialTokens() { for (let i = 0; i < 50; i++) n++; return true; }, get maxLength() { for (let i = 0; i < 50; i++) n++; return 4; }, get padTo() { return 6; } }; if (tok.encode('ab ab ab', o).length === 6) ok(); try { tok.encodeBatch(['a', 'b'], { padding: 'longest' }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "json truncation and padding options", NSH "let n = 0; const all = tok.encode('ab ab ab').length; const o = { get truncation() { for (let i = 0; i < 50; i++) n++; return false; }, get padding() { for (let i = 0; i < 50; i++) n++; return false; }, get truncateSide() { return 'left'; }, get padSide() { return 'left'; } }; if (tok.encode('ab ab ab', o).length === all) ok(); if (tok.encode('ab ab ab', { maxLength: 4, truncateSide: 'left' }).length === 4) ok(); try { tok.encode('a', { truncation: false, maxLength: 2 }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { tok.encodeBatch(['a'], { padding: 'x' }); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },
    { "json batch and encodeInto", NSH "const b = tok.encodeBatch(['ab', 'a, b'], { addSpecialTokens: false }); if (b.length === 2) ok(); const out = new Uint32Array(8); const r = tok.encodeInto(out, 'ab ab'); if (r.written === 4) ok(); try { tok.encodeInto(new Uint32Array(1), 'ab ab'); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },
    { "json errors thrown and caught", NSH "const SENT = new Error('s'); const o = { get maxLength() { throw SENT; } }; try { tok.encode('a', o); leak('no throw'); } catch (e) { if (e === SENT) ok(); else leak(e); } try { tok.encode('a', { nope: 1 }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { tok.encode('a', { maxLength: 0 }); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } try { tok.decode([999]); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } try { tok.encode(Uint8Array.of(0xff)); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },
    { "fromJSON failures and UnicodeNormalize", "const N = await import('dyna:nlp'); const te = new TextEncoder(); let nbad = 0; for (const bad of ['', '{', '[]', '{\"model\":{\"type\":\"BPE\"}}', '{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"normalizer\":{\"type\":\"Precompiled\"}}']) { try { N.Tokenizer.fromJSON(te.encode(bad)); leak('no throw'); } catch (e) { if (e instanceof SyntaxError || e instanceof TypeError) nbad++; else leak(e); } } if (nbad === 5) ok(); try { N.Tokenizer.fromJSON('/nonexistent/t.json'); leak('no throw'); } catch (e) { ok(); } if (N.unicodeNormalize('e\\u0301', 'NFC') === '\\u00e9') ok(); if (N.unicodeNormalize(te.encode('\\ufb01'), 'NFKC').length === 2) ok(); try { N.unicodeNormalize('a', 'nfc'); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } try { N.unicodeNormalize(Uint8Array.of(0xc0), 'NFC'); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },

    { "encode count decode", NS "if (tok.encode('abab').length === 2) ok(); if (tok.count('abc') === 2) ok(); if (tok.decode(tok.encode('abc')) === 'abc') ok(); if (tok.decodeBytes([97, 98]).length === 2) ok();\n" },
    { "options getters run JS", NS "let n = 0; const o = { get allowedSpecial() { for (let i = 0; i < 50; i++) n++; return 'all'; }, get disallowedSpecial() { for (let i = 0; i < 50; i++) n++; return []; } }; if (tok.encode('a<|e|>', o).length === 2) ok();\n" },
    { "array options and batch", NS "const o = { allowedSpecial: ['<|e|>'] }; if (tok.encode('<|e|>', o)[0] === 300) ok(); const b = tok.encodeBatch(['ab', 'bc', 'x'], o); if (b.length === 3) ok();\n" },
    { "encodeInto resumes", NS "const out = new Uint32Array(1); const r = tok.encodeInto(out, 'ab ab'); if (r.written === 1 && r.read === 2) ok(); const r2 = tok.encodeInto(new Uint32Array(8), enc.encode('ab bc')); if (r2.read === 5) ok();\n" },
    { "errors thrown and caught", NS "try { tok.encode(Uint8Array.of(0xff)); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } try { tok.encode('<|e|>'); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } try { tok.decode([5000]); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } try { tok.encode(5); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "hostile proxies", NS "const SENT = new Error('s'); const p = new Proxy(['<|e|>'], { get(t, k) { if (k === 'length') throw SENT; return t[k]; } }); try { tok.encode('a', { allowedSpecial: p }); leak('no throw'); } catch (e) { if (e === SENT) ok(); else leak(e); } try { tok.decode(p); leak('no throw'); } catch (e) { if (e === SENT) ok(); else leak(e); }\n" },
    { "fromTiktoken failures and close", "const N = await import('dyna:nlp'); try { N.Tokenizer.fromTiktoken(new Uint8Array(4)); leak('no throw'); } catch (e) { if (e instanceof SyntaxError || e instanceof RangeError) ok(); else leak(e); } try { N.Tokenizer.fromTiktoken('/nonexistent/v.tiktoken'); leak('no throw'); } catch (e) { ok(); } const enc = new TextEncoder(); let L = ''; for (let i = 0; i < 256; i++) L += btoa(String.fromCharCode(i)) + ' ' + i + '\\n'; const t = N.Tokenizer.fromTiktoken(enc.encode(L)); t.close(); if (t.closed) ok();\n" },
    { "json encodeOffload resolves", NSH "const r = await tok.encodeOffload('ab, '.repeat(100)); if (r.length === 202) ok(); try { await tok.encodeBatchOffload(['ab', 'b'], { padding: 'longest' }); leak('no rejection'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "json encodeOffload rejects", NSH "try { await tok.encodeOffload(5); leak('no rejection'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { await tok.encodeOffload(Uint8Array.of(0xff)); leak('no rejection'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },
    { "fromJSONOffload resolves and rejects", NSH "const t2 = await N.Tokenizer.fromJSONOffload(new TextEncoder().encode(J)); if (t2.encode('ab').length === 3) ok(); try { await N.Tokenizer.fromJSONOffload(new Uint8Array(3)); leak('no rejection'); } catch (e) { if (e instanceof SyntaxError) ok(); else leak(e); } try { await N.Tokenizer.fromJSONOffload('/nonexistent/t.json'); leak('no rejection'); } catch (e) { ok(); }\n" },
    { "large encodeBatch past a stop check", NS "const big = Array(40).fill('ab '.repeat(1000)); const b = tok.encodeBatch(big); if (b.length === 40) ok();\n" },
    { "large encodeBatchOffload past a stop check", NS "const big = Array(40).fill('ab '.repeat(1000)); const b = await tok.encodeBatchOffload(big); if (b.length === 40) ok();\n" },
    { "json large encodeBatch past a stop check", NSH "const big = Array(40).fill('ab '.repeat(1000)); const b = tok.encodeBatch(big); if (b.length === 40) ok();\n" },
    { "json large encodeBatchOffload past a stop check", NSH "const big = Array(40).fill('ab '.repeat(1000)); const b = await tok.encodeBatchOffload(big); if (b.length === 40) ok();\n" },
    { "fromTiktokenOffload resolves and rejects", NS "const t2 = await N.Tokenizer.fromTiktokenOffload(enc.encode(L), { special: { '<|z|>': 900 } }); if (t2.encode('ab').length === 1) ok(); try { await N.Tokenizer.fromTiktokenOffload(Uint8Array.of(33)); leak('no rejection'); } catch (e) { if (e instanceof SyntaxError) ok(); else leak(e); } try { await N.Tokenizer.encodingOffload('cl100k_base', { vocab: enc.encode(L) }); leak('no rejection'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },
    { "encodeOffload resolves", NS "const r = await tok.encodeOffload('ab'.repeat(200)); if (r.length === 200) ok();\n" },
    { "encodeBatchOffload resolves", NS "const b = await tok.encodeBatchOffload(['ab', 'bc']); if (b.length === 2) ok();\n" },
    { "encodeOffload rejects", NS "try { await tok.encodeOffload('<|e|>'); leak('no rejection'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },
    { "encodeOffload rejects on a bad argument", NS "try { await tok.encodeOffload(5); leak('no rejection'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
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
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        alarm(1800);
        isweep_case(cases[i][0], cases[i][1], max_n);
    }
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            alarm(1800);
            oom_case(cases[i][0], cases[i][1]);
        }
    isweep_leave_workdir();
    rc = isweep_report("nlp_isweep");
    printf("nlp_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
