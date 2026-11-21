// timeout: 600
// flags: --test-hooks
// covers: contract dyna:nn.* -- cases derived from the d.ts only, against independent models
// ORACLE: tensor ops are recomputed in f64; hostile files and calls end in documented errors.
import * as nn from "dyna:nn";
import * as file from "dyna:file";
import { reseed, makeWeights, safetensorsBytes, TINY_CONFIG } from "../lib/nn-fixture.js";
import { check, rnd, done, err, rej } from "../lib/contract.js";
const { Tensor } = nn;
const arr = (x) => Array.from(x);
const val = () => (rnd(4001) - 2000) / 256;
const close = (a, b, tol) => a.length === b.length && a.every((x, i) => Math.abs(x - b[i]) <= tol * (1 + Math.abs(b[i])));
for (let it = 0; it < 400; it++) {
    const big = it % 20 === 0;
    const M = rnd(big ? 200 : 20), K = (rnd(4) === 0 ? 32 * rnd(5) : rnd(big ? 200 : 40)), N = rnd(big ? 200 : 20);
    const adt = ["f32", "f16", "bf16"][rnd(3)];
    let bdt = ["f32", "f16", "bf16", "q8_0", "q4_0"][rnd(5)];
    if (bdt[0] === "q" && K % 32) bdt = "f32";
    const q = bdt[0] === "q", ta = rnd(2) === 1, tb = q ? true : rnd(2) === 1;
    const aa = q ? "f32" : adt;
    const as = ta ? [K, M] : [M, K], bs = tb ? [N, K] : [K, N];
    let a, b;
    try { a = Tensor.from(Float32Array.from({ length: M * K }, val), as, aa); b = Tensor.from(Float32Array.from({ length: N * K }, val), bs, bdt); }
    catch (e) { check("from rejects a shape", false, JSON.stringify([as, aa, bs, bdt]) + e.message); continue; }
    const A = a.toFloat32Array(), B = b.toFloat32Array(), alpha = [1, 0, -2.5][rnd(3)];
    const want = new Float64Array(M * N);
    for (let i = 0; i < M; i++) for (let j = 0; j < N; j++) { let s = 0; for (let k = 0; k < K; k++) s += A[ta ? k * M + i : i * K + k] * B[tb ? j * K + k : k * N + j]; want[i * N + j] = alpha * s; }
    const tag = aa + "x" + bdt + (ta ? " transA" : "") + (tb ? "" : " noTransB");
    const tol = q ? 0.08 : aa === "f32" && bdt === "f32" ? 1e-4 : 2e-2;
    const scale = Math.max(1, ...want.map(Math.abs));
    const near = (g, w) => g.length === w.length && g.every((x, i) => Math.abs(x - w[i]) <= tol * scale);
    try {
        const o = { transA: ta, transB: tb, alpha, threads: [1, 2, 256][rnd(3)] };
        const r = await nn.matmul(a, b, o);
        check("matmul shape", r.shape.join() === [M, N].join(), r.shape);
        check("matmul equals the f64 reference " + (q ? "quantized" : "float"), near(r.toFloat32Array(), want), tag + " " + [M, K, N]);
        const seed = Float32Array.from({ length: M * N }, val), beta = [0, 1, 0.5][rnd(3)];
        const out = Tensor.from(beta === 0 ? seed.map(() => NaN) : seed, [M, N]);
        await nn.matmulInto(out, a, b, { ...o, beta });
        check("matmulInto equals reference", near(out.toFloat32Array(), want.map((x, i) => x + (beta === 0 ? 0 : beta * seed[i]))), tag + " beta " + beta + " " + [M, K, N]);
    } catch (e) { check("matmul throws only for the documented quantized shape", q && (ta || !tb) && e instanceof TypeError, tag + " " + [M, K, N] + " " + e.message); }
}
for (let it = 0; it < 200; it++) {
    const rows = rnd(5), v = Float32Array.from({ length: rows * 64 }, () => val() * [1, 1e3, 1e-3][rnd(3)]);
    const t = Tensor.from(v, [rows, 64]);
    for (const f of ["q8_0", "q4_0"]) {
        const qt = await nn.quantize(t, f), back = (await nn.dequantize(qt)).toFloat32Array();
        for (let b = 0; b < v.length; b += 32) {
            const m = Math.max(...v.subarray(b, b + 32).map(Math.abs)), step = m / (f === "q8_0" ? 127 : 8);
            check("quantize error within one step " + f, v.subarray(b, b + 32).every((x, i) => Math.abs(back[b + i] - x) <= step * 1.01 + Math.abs(x) * 1e-3 + 1e-7), "max " + m);
        }
        check("toFloat32Array of quantized equals dequantize " + f, arr(qt.toFloat32Array()).join() === arr(back).join());
        check("fromBytes(toBytes) round trip " + f, arr(Tensor.fromBytes(qt.toBytes(), [rows, 64], f).toBytes()).join() === arr(qt.toBytes()).join());
        check("from(values, dtype) equals quantize " + f, arr(Tensor.from(v, [rows, 64], f).toBytes()).join() === arr(qt.toBytes()).join());
    }
}
const x = Tensor.from(new Float32Array(300 * 300).fill(1), [300, 300]), y = Tensor.from(new Float32Array(300 * 300), [300, 300]);
const p = nn.matmulInto(y, x, x);
const e1 = err(() => y.toFloat32Array()), e2 = err(() => x.close()), e3 = await rej(() => nn.matmulInto(y, x, x)), e4 = await rej(() => nn.matmul(y, x));
await p;
check("reading a written tensor throws TypeError", e1 instanceof TypeError, e1);
check("closing a used tensor throws TypeError", e2 instanceof TypeError, e2);
check("second matmulInto on a busy out rejects", e3 instanceof TypeError, e3);
check("matmul reading a written tensor rejects", e4 instanceof TypeError, e4);
check("out equal to input rejects", (await rej(() => nn.matmulInto(x, x, x))) instanceof TypeError);
for (const bad of [0, 257, 1.5, -1, "2"]) check("bad threads rejects " + bad, (await rej(() => nn.matmul(x, x, { threads: bad }))) !== null);
check("unknown matmul option rejects", (await rej(() => nn.matmul(x, x, { treads: 1 }))) instanceof TypeError);

const dir = String(file.makeTempDir("bb_nn_")), path = (n) => dir + "/" + n;
reseed(777);
const CFG = TINY_CONFIG, W = makeWeights(CFG), good = safetensorsBytes(W, { a: "b" });
file.writeFile(path("g"), good);
const hl = Number(new DataView(good.buffer).getBigUint64(0, true));
const header = JSON.parse(new TextDecoder().decode(good.subarray(8, 8 + hl)));
const BAD = [null, true, 0, -1, 1.5, 4294967296, 1e308, "", "x", [], [0], [1, 2, 3], [-1], {}, [0, 0], "F64", "I8", [4294967296, 4294967296]];
let loaded = 0;
for (let i = 0; i < 4000; i++) {
    let bytes;
    if (i % 3 === 0) {
        bytes = good.slice();
        for (let f = rnd(4); f >= 0; f--) bytes[rnd(8 + hl)] ^= 1 << rnd(8);
        if (rnd(5) === 0) bytes = bytes.slice(0, rnd(bytes.length));
    } else {
        const h = structuredClone(header), keys = Object.keys(h), k = keys[rnd(keys.length)];
        const field = ["dtype", "shape", "data_offsets"][rnd(3)];
        if (rnd(6) === 0) h[k] = BAD[rnd(BAD.length)]; else if (rnd(6) === 0) delete h[k][field]; else h[k][field] = BAD[rnd(BAD.length)];
        const hb = new TextEncoder().encode(JSON.stringify(h) + " ".repeat(rnd(9)));
        bytes = new Uint8Array(8 + hb.length + good.length - 8 - hl);
        new DataView(bytes.buffer).setUint32(0, hb.length, true);
        bytes.set(hb, 8); bytes.set(good.subarray(8 + hl), 8 + hb.length);
    }
    file.writeFile(path("m"), bytes);
    let st;
    try { st = await nn.loadSafetensors(path("m"), { copy: i % 2 === 0 }); } catch (e) { check("bad file error class", e instanceof SyntaxError, e.name + ": " + e.message); continue; }
    loaded++;
    try {
        for (const n of st.names) { st.info(n); const e = err(() => st.get(n).toFloat32Array()); check("get error class", !e || e instanceof TypeError || e instanceof RangeError, e && e.message); }
        const e = await rej(() => nn.BertEncoder.create(st, CFG));
        check("create error class", !e || e instanceof RangeError || e instanceof TypeError, e && e.name + ": " + e.message);
    } finally { st.close(); }
}
console.log("mutated safetensors loaded " + loaded);

const st = await nn.loadSafetensors(path("g"));
for (const weights of ["native", "f32", "f16"]) {
    const enc = await nn.BertEncoder.create(st, CFG, { weights });
    for (let it = 0; it < 60; it++) {
        const rows = Array.from({ length: 1 + rnd(5) }, () => Array.from({ length: 1 + rnd(it % 10 ? 8 : enc.maxSequence) }, () => rnd(enc.vocabSize)));
        const opts = { pooling: rnd(2) ? "cls" : "mean", normalize: rnd(2) === 1, threads: [1, 4][rnd(2)] };
        const ragged = await enc.embed(rows, opts);
        check("embed length", ragged.length === rows.length * enc.dim);
        for (let r = 0; r < rows.length; r++) {
            const one = await enc.embed(rows[r], opts), row = ragged.subarray(r * enc.dim, (r + 1) * enc.dim);
            check("a padded batch row equals the sequence alone " + opts.pooling, close(arr(row), arr(one), 1e-3), "len " + rows[r].length);
            if (opts.normalize) check("normalised embedding has norm 1", Math.abs(Math.hypot(...one) - 1) < 1e-3, Math.hypot(...one));
        }
        const L = 1 + rnd(8), flat = Uint32Array.from({ length: L * 3 }, () => rnd(enc.vocabSize));
        const fb = await enc.embed(flat, { ...opts, batch: 3 });
        check("flat batch equals nested", close(arr(fb), arr(await enc.embed([0, 1, 2].map((r) => arr(flat.subarray(r * L, (r + 1) * L))), opts)), 1e-6));
        check("Int32Array equals Uint32Array", arr(await enc.embed(new Int32Array(flat), { ...opts, batch: 3 })).join() === arr(fb).join());
        const mask = Array.from({ length: L }, (_, i) => (i === 0 || rnd(2) ? 1 : 0)), seq = flat.slice(0, L), other = seq.map((v, i) => (mask[i] ? v : (v + 1) % enc.vocabSize));
        check("a masked token does not change the embedding", close(arr(await enc.embed(seq, { ...opts, attentionMask: mask })), arr(await enc.embed(other, { ...opts, attentionMask: mask })), 1e-5), mask);
    }
    const sab = new Uint32Array(new SharedArrayBuffer(16));
    check("SharedArrayBuffer ids work", (await enc.embed(sab)).length === enc.dim);
    for (const [bad, o] of [[[], undefined], [[[]], undefined], [[enc.vocabSize], undefined], [[-1], undefined], [[1.5], undefined], [[1, 2, 3], { batch: 2 }], [[1], { batch: 0 }], [new Array(enc.maxSequence + 1).fill(1), undefined], [[1], { attentionMask: [1, 1] }], [[1], { tokenTypeIds: [99] }], [new Float32Array([NaN]), undefined], [[1], { pooling: "x" }]]) {
        const e = await rej(() => enc.embed(bad, o));
        if (e === null && (bad.length === 0 || bad[0]?.length === 0)) continue;
        check("hostile embed input rejects RangeError or TypeError", e instanceof RangeError || e instanceof TypeError, JSON.stringify([arr(bad).slice(0, 6), o]) + " -> " + (e ? e.name + e.message : "resolved"));
    }
    const dim = enc.dim, running = enc.embed(new Array(enc.maxSequence).fill(1));
    const busy = await rej(() => enc.embed([1]));
    enc.close();
    check("close while running keeps the call", (await running).length === dim);
    check("use after close rejects", (await rej(() => enc.embed([1]))) instanceof TypeError, busy);
}
file.removeAll(dir);
done("nn black box");
