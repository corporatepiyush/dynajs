// covers: c:src/modules/nn/nn-module.c c:src/modules/nn/nn-safetensors.c c:src/modules/nn/nn-bert.c c:src/core/tensork/tensork-bert.c c:src/core/tensork/tensork-st.c c:src/core/tensork/tensork-core.c c:src/core/tensork/tensork-gemm.c -- dyna:nn under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/posix/test_posix_isweep.c is the template):
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N; matmul, quantize and dequantize run as fibers
//             (the 256-cubed product is above the offload threshold, so it runs on a pool thread and settles through the loop), and a
//             native that swallows the uncatchable exception lets JS run on and fails the case;
//  oom:       tests/lib/dyn-oomrt.h refuses allocation N once; each run must end without a crash and, when it ends normally, with no
//             exception left pending (Tensor storage, the job record, rejection objects and shape parsing all allocate).
// Cases named "fiber: ..." run through dyn_fiber_start; the glue now leaves an uncatchable interrupt pending (it used to JS_GetException it).
// "fiber-offload: ..." cases leave the loop thread (matmul above ~4 MFLOP, loadSafetensors of a file of 256 KiB or more) and settle through the loop's completion post; an interrupt that lands there must end the script uncatchably.
// "stop: ..." cases leave a job in flight or run kernels inline; "stop: polls ..." check that quantize, a converting create and an inline embed poll between kernels.
// Usage: test_nn_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define NN "const N = await import('dyna:nn');\n"

#define FIX FIX_AT("const H = 8, I = 16, V = 10, P = 8;")
#define FIX_AT(dims) FIX_TENSORS(dims) FIX_SAVE
#define FIX_TENSORS(dims) \
    "const F = await import('dyna:file'); " dims " const T = {}; const add = (n, s, v) => { T[n] = { s, d: new Float32Array(s.reduce((a, b) => a * b, 1)).fill(v) }; };\n" \
    "add('embeddings.word_embeddings.weight', [V, H], 0.1); add('embeddings.position_embeddings.weight', [P, H], 0.05); add('embeddings.token_type_embeddings.weight', [2, H], 0.02); add('embeddings.LayerNorm.weight', [H], 1); add('embeddings.LayerNorm.bias', [H], 0);\n" \
    "for (const [n, r, c] of [['attention.self.query', H, H], ['attention.self.key', H, H], ['attention.self.value', H, H], ['attention.output.dense', H, H], ['intermediate.dense', I, H], ['output.dense', H, I]]) { add('encoder.layer.0.' + n + '.weight', [r, c], 0.1); add('encoder.layer.0.' + n + '.bias', [r], 0.01); }\n" \
    "for (const n of ['attention.output.LayerNorm', 'output.LayerNorm']) { add('encoder.layer.0.' + n + '.weight', [H], 1); add('encoder.layer.0.' + n + '.bias', [H], 0); }\n"
#define FIX_SAVE \
    "const hd = {}; let off = 0; for (const k of Object.keys(T)) { const b = T[k].d.byteLength; hd[k] = { dtype: 'F32', shape: T[k].s, data_offsets: [off, off + b] }; off += b; } let js = JSON.stringify(hd); js += ' '.repeat((8 - js.length % 8) % 8); const hb = new TextEncoder().encode(js); const img = new Uint8Array(8 + hb.length + off); new DataView(img.buffer).setBigUint64(0, BigInt(hb.length), true); img.set(hb, 8); let at = 8 + hb.length; for (const k of Object.keys(T)) { img.set(new Uint8Array(T[k].d.buffer), at); at += T[k].d.byteLength; }\n" \
    "const d = F.makeTempDir('nnisw_'); const p = String(d) + '/m.safetensors'; F.writeFile(p, img); const CFG = { hidden_size: H, num_hidden_layers: 1, num_attention_heads: 2, intermediate_size: I, vocab_size: V, max_position_embeddings: P };\n"

#define FIX_HEAD \
    "add('pooler.dense.weight', [H, H], 0.1); add('pooler.dense.bias', [H], 0.01); add('classifier.weight', [3, H], 0.1); add('classifier.bias', [3], 0.01);\n"
#define FIX_CROSS_AT(dims) FIX_TENSORS(dims) FIX_HEAD FIX_SAVE "const XCFG = { ...CFG, num_labels: 3, id2label: { 0: 'a', 1: 'b', 2: 'c' } };\n"
#define FIX_CROSS FIX_CROSS_AT("const H = 8, I = 16, V = 10, P = 8;")
#define FIX_CROSS_MID FIX_CROSS_AT("const H = 64, I = 256, V = 10, P = 16;")
#define FIX_MID FIX_AT("const H = 64, I = 256, V = 10, P = 16;")
#define FIX_Q FIX_AT("const H = 32, I = 64, V = 10, P = 8;")
#define MAKE_Q(dtype) NN FIX_Q "const st = await N.loadSafetensors(p); const enc = await N.BertEncoder.create(st, CFG" dtype "); if (enc.dim === H) ok(); enc.close(); st.close(); F.removeAll(d);\n"
#define QUANT(rows) NN "const t = N.Tensor.from(new Float32Array(" rows " * 4096).fill(0.5), [" rows ", 4096]); const q = await N.quantize(t, 'q8_0'); if (q.size === t.size) ok();\n"

static const char* const cases[][2] = {
    { "fiber: control, dyna:vec add", "const V = await import('dyna:vec'); const v = new V.VectorIndex({ dims: 2 }); await v.add(Uint32Array.of(1), Float32Array.of(1, 2)); ok();\n" },
    { "rejections without a fiber", NN "await N.matmul(1, 2).then(() => leak('no reject'), (e) => { if (e instanceof TypeError) ok(); else leak(e); }); await N.quantize(N.Tensor.from([1], [1]), 'q8_0').then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); });\n" },
    { "tensor from values and back", NN "const t = N.Tensor.from([1, 2, 3, 4, 5, 6], [2, 3]); const f = t.toFloat32Array(); if (f[5] === 6 && t.shape.length === 2 && t.byteLength === 24) ok();\n" },
    { "tensor dtypes and bytes", NN "const t = N.Tensor.from(new Float32Array(64).fill(1), [2, 32], 'q8_0'); const b = t.toBytes(); const u = N.Tensor.fromBytes(b, [2, 32], 'q8_0'); if (b.length === 68 && u.toFloat32Array()[0] > 0.99) ok(); const h = N.Tensor.from([1, 2], [2], 'f16'); if (h.toFloat32Array()[1] === 2) ok();\n" },
    { "tensor errors", NN "try { new N.Tensor([-1]); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); } try { N.Tensor.from([1, 'x']); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { new N.Tensor({ get length() { throw new SyntaxError('g'); } }); leak('no throw'); } catch (e) { if (e instanceof SyntaxError) ok(); else leak(e); }\n" },
    { "fiber: matmul small", NN "const a = N.Tensor.from([1, 2, 3, 4, 5, 6], [2, 3]), b = N.Tensor.from([1, 0, 0, 0, 1, 0], [2, 3]); const c = await N.matmul(a, b); const f = c.toFloat32Array(); if (f[0] === 1 && f[1] === 2 && f[3] === 5) ok();\n" },
    { "fiber-offload: matmul offloaded", NN "const a = new N.Tensor([256, 256]), b = new N.Tensor([256, 256]); const c = await N.matmul(a, b); if (c.size === 65536) ok();\n" },
    { "fiber: matmulInto and rejections", NN "const a = N.Tensor.from([1, 2, 3, 4], [2, 2]), b = N.Tensor.from([1, 0, 0, 1], [2, 2]), o = new N.Tensor([2, 2]); const r = await N.matmulInto(o, a, b, { alpha: 2 }); if (r === o && o.toFloat32Array()[3] === 8) ok(); await N.matmulInto(a, a, b).then(() => leak('no reject'), (e) => { if (e instanceof TypeError) ok(); else leak(e); }); await N.matmul(1, 2).then(() => leak('no reject'), (e) => { if (e instanceof TypeError) ok(); else leak(e); });\n" },
    { "fiber: quantize and dequantize", NN "const t = N.Tensor.from(Float32Array.from({ length: 64 }, (_, i) => i - 32), [2, 32]); const q = await N.quantize(t, 'q4_0'); const d = await N.dequantize(q); if (q.dtype === 'q4_0' && d.size === 64) ok(); await N.quantize(t, 'bad').then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); });\n" },
    { "fiber: quantized matmul", NN "const w = await N.quantize(N.Tensor.from(new Float32Array(64).fill(0.5), [2, 32]), 'q8_0'); const a = N.Tensor.from(new Float32Array(32).fill(1), [1, 32]); const c = await N.matmul(a, w); if (Math.abs(c.toFloat32Array()[0] - 16) < 0.2) ok();\n" },
    { "fiber: loadSafetensors and accessors", NN FIX "const st = await N.loadSafetensors(p); if (st.names.length === Object.keys(T).length && st.has('embeddings.word_embeddings.weight')) ok(); const t = st.get('embeddings.LayerNorm.weight'); if (t.size === H && t.toFloat32Array()[0] === 1) ok(); const all = st.tensors(); if (Object.keys(all).length === st.names.length && st.info('encoder.layer.0.output.dense.weight').shape[1] === I && Object.keys(st.metadata).length === 0) ok(); st.close(); F.removeAll(d);\n" },
    { "fiber: loadSafetensors refusals", NN FIX "await N.loadSafetensors(p + '.missing').then(() => leak('no reject'), (e) => { if (e instanceof Error) ok(); else leak(e); }); F.writeFile(p + '.bad', new Uint8Array(32)); await N.loadSafetensors(p + '.bad').then(() => leak('no reject'), (e) => { if (e instanceof SyntaxError) ok(); else leak(e); }); await N.loadSafetensors(5).then(() => leak('no reject'), (e) => { if (e instanceof TypeError) ok(); else leak(e); }); try { new N.SafeTensors(); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } F.removeAll(d);\n" },
    { "fiber-offload: loadSafetensors large file", NN "const F = await import('dyna:file'); const n = 80000; const hdr = JSON.stringify({ x: { dtype: 'F32', shape: [n], data_offsets: [0, n * 4] } }); const hb = new TextEncoder().encode(hdr + ' '.repeat((8 - hdr.length % 8) % 8)); const img = new Uint8Array(8 + hb.length + n * 4); new DataView(img.buffer).setBigUint64(0, BigInt(hb.length), true); img.set(hb, 8); const d = F.makeTempDir('nnisw_'); const p = String(d) + '/big.safetensors'; F.writeFile(p, img); const st = await N.loadSafetensors(p); if (st.get('x').size === n && st.byteLength === img.length) ok(); const c = await N.loadSafetensors(p, { copy: true }); if (c.names[0] === 'x') ok(); st.close(); c.close(); F.removeAll(d);\n" },
    { "misaligned safetensors data in tensor ops", NN FIX_Q "const raw = F.readFile(p, { bytes: true }); const hl = Number(new DataView(raw.buffer, raw.byteOffset).getBigUint64(0, true)); const out = new Uint8Array(raw.length + 1); new DataView(out.buffer).setBigUint64(0, BigInt(hl + 1), true); out.set(raw.subarray(8, 8 + hl), 8); out.fill(32, 8 + hl, 8 + hl + 1); out.set(raw.subarray(8 + hl), 8 + hl + 1); F.writeFile(p, out);\n" "const st = await N.loadSafetensors(p); const w = st.get('encoder.layer.0.intermediate.dense.weight'); const x = N.Tensor.from(new Float32Array(32).fill(1), [1, 32]); const t = await N.matmul(x, w, { transB: true }); const q = await N.quantize(w, 'q8_0'); const back = await N.dequantize(w); if (t.size === 64 && q.size === w.size && back.size === w.size && w.toFloat32Array()[5] > 0 && w.toBytes().length === w.byteLength) ok(); st.close(); F.removeAll(d);\n" },
    { "misaligned safetensors data in an encoder", NN FIX_Q "const raw = F.readFile(p, { bytes: true }); const hl = Number(new DataView(raw.buffer, raw.byteOffset).getBigUint64(0, true)); const out = new Uint8Array(raw.length + 3); new DataView(out.buffer).setBigUint64(0, BigInt(hl + 3), true); out.set(raw.subarray(8, 8 + hl), 8); out.fill(32, 8 + hl, 8 + hl + 3); out.set(raw.subarray(8 + hl), 8 + hl + 3); F.writeFile(p, out);\n" "const st = await N.loadSafetensors(p); const enc = await N.BertEncoder.create(st, CFG); const r = await enc.embed([[1, 2, 3], [4]]); if (r.length === 2 * H && r.every(Number.isFinite)) ok(); enc.close(); st.close(); F.removeAll(d);\n" },
    { "fiber: BertEncoder create and embed", NN FIX "const st = await N.loadSafetensors(p); const enc = await N.BertEncoder.create(st, CFG); const r = await enc.embed([[1, 2, 3], [4]]); if (r.length === 2 * H && enc.dim === H) ok(); const c = await enc.embed(Uint32Array.of(1, 2, 3, 4), { batch: 2, pooling: 'cls', normalize: false }); if (c.length === 2 * H) ok(); await enc.embed([99]).then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); enc.close(); st.close(); F.removeAll(d);\n" },
    { "fiber: CrossEncoder create and score", NN FIX_CROSS "const st = await N.loadSafetensors(p); const enc = await N.CrossEncoder.create(st, XCFG); const r = await enc.score([[1, 2, 3], [4]], { tokenTypeIds: [[0, 0, 1], [0]] }); if (r.length === 6 && enc.labels === 3) ok(); const c = await enc.score(Uint32Array.of(1, 2, 3, 4), { batch: 2, activation: 'sigmoid', threads: 1 }); if (c.length === 6 && enc.maxSequence === P && enc.workBytes > 0) ok(); await enc.score([99]).then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); await enc.score([1], { activation: 'x' }).then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); enc.close(); st.close(); F.removeAll(d);\n" },
    { "fiber: CrossEncoder create refusals", NN FIX_CROSS "const st = await N.loadSafetensors(p); await N.CrossEncoder.create(st, { ...XCFG, num_labels: 2 }).then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); await N.CrossEncoder.create(st, { ...XCFG, id2label: 1 }).then(() => leak('no reject'), (e) => { if (e instanceof TypeError) ok(); else leak(e); }); await N.CrossEncoder.create(st, { ...XCFG, position_embedding_type: 'relative_key' }).then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); await N.CrossEncoder.create(st, XCFG, { prefix: 'bert.' }).then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); await N.CrossEncoder.create(1, XCFG).then(() => leak('no reject'), (e) => { if (e instanceof TypeError) ok(); else leak(e); }); try { new N.CrossEncoder(); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } st.close(); F.removeAll(d);\n" },
    { "stop: score in flight at an interrupt", NN FIX_CROSS_MID "const st = await N.loadSafetensors(p); const enc = await N.CrossEncoder.create(st, XCFG); const p1 = enc.score(new Uint32Array(64).fill(1), { batch: 4 }); for (let i = 0; i < 12; i++) { } const r = await p1; if (r.length === 12) ok(); enc.close(); st.close(); F.removeAll(d);\n" },
    { "stop: matmul in flight at an interrupt", NN "const a = new N.Tensor([256, 256]), b = new N.Tensor([256, 256]); const p1 = N.matmul(a, b); for (let i = 0; i < 12; i++) { } const c = await p1; if (c.size === 65536) ok();\n" },
    { "stop: embed in flight at an interrupt", NN FIX_MID "const st = await N.loadSafetensors(p); const enc = await N.BertEncoder.create(st, CFG); const p1 = enc.embed(new Uint32Array(64).fill(1), { batch: 4 }); for (let i = 0; i < 12; i++) { } const r = await p1; if (r.length === 4 * H) ok(); enc.close(); st.close(); F.removeAll(d);\n" },
    { "stop: inline quantize", QUANT("12") },
    { "stop: inline converting create", MAKE_Q(", { weights: 'q8_0' }") },
    { "fiber: BertEncoder create refusals", NN FIX "const st = await N.loadSafetensors(p); await N.BertEncoder.create(st, { ...CFG, num_hidden_layers: 2 }).then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); await N.BertEncoder.create(st, { ...CFG, hidden_size: 7 }).then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); await N.BertEncoder.create(st, CFG, { weights: 'q8_0' }).then(() => leak('no reject'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); await N.BertEncoder.create(1, CFG).then(() => leak('no reject'), (e) => { if (e instanceof TypeError) ok(); else leak(e); }); st.close(); F.removeAll(d);\n" },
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

static long polls_of(const char* body)
{
    size_t len = strlen(ISWEEP_PRE) + strlen(body) + 1;
    char* src = malloc(len);
    int rc;
    if (!src)
        return -1;
    snprintf(src, len, "%s%s", ISWEEP_PRE, body);
    rc = isweep_once(src, LONG_MAX);
    free(src);
    return rc == 0 && isw.oks > 0 && !isw.leaks && !isw.pre_leaks ? isw.calls : -1;
}

static void polls_case(const char* name, const char* small, const char* big, long at_least)
{
    const char* only = getenv("ISWEEP_ONLY");
    long a, b;
    double c0;
    int ok;
    if (only && !strstr(name, only))
        return;
    if (isweep_shard_skip() || isweep_case_cached("p", name, big, at_least))
        return;
    c0 = isweep_now_ms();
    a = polls_of(small);
    b = polls_of(big);
    ok = a >= 0 && b - a >= at_least;
    isw_checks++;
    if (!ok)
        isw_fails++;
    printf("  %s: [%s] %ld -> %ld polls (want +%ld)\n", ok ? "ok" : "FAIL", name, a, b, at_least);
    isweep_case_done(ok, "%ld -> %ld polls (want +%ld)", a, b, at_least);
    isweep_timeline(ISWEEP_PROG, name, ok ? "ok" : "fail", isweep_now_ms() - c0);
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
    polls_case("stop: polls quantize", QUANT("1"), QUANT("12"), 11);
    polls_case("stop: polls converting create", MAKE_Q(""), MAKE_Q(", { weights: 'q8_0' }"), 6);
    polls_case("stop: polls inline embed", NN FIX "const st = await N.loadSafetensors(p); const enc = await N.BertEncoder.create(st, CFG); ok(); enc.close(); st.close(); F.removeAll(d);\n", NN FIX "const st = await N.loadSafetensors(p); const enc = await N.BertEncoder.create(st, CFG); await enc.embed([1, 2, 3]); ok(); enc.close(); st.close(); F.removeAll(d);\n", 6);
    polls_case("stop: polls inline score", NN FIX_CROSS "const st = await N.loadSafetensors(p); const enc = await N.CrossEncoder.create(st, XCFG); ok(); enc.close(); st.close(); F.removeAll(d);\n", NN FIX_CROSS "const st = await N.loadSafetensors(p); const enc = await N.CrossEncoder.create(st, XCFG); await enc.score([1, 2, 3]); ok(); enc.close(); st.close(); F.removeAll(d);\n", 6);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        isweep_case(cases[i][0], cases[i][1], max_n);
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            oom_case(cases[i][0], cases[i][1]);
    isweep_leave_workdir();
    rc = isweep_report("nn_isweep");
    printf("nn_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
