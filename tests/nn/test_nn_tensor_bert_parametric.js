// covers: contract dyna:nn.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as NN from "dyna:nn";
import * as M from "dyna:mathx";
import * as F from "dyna:file";

const t = suite("nn-tensor-bert-parametric");
const tr = createTracker("nn-tensor-bert");
let tmpDir = null;

t.before(() => {
    tmpDir = F.makeTempDir("dyna-param-nn-");
});

t.after(() => {
    if (tmpDir) {
        try { F.removeAll(tmpDir); } catch (_) {}
        tmpDir = null;
    }
});

function buildSafetensors(entries, metadata) {
    let offset = 0;
    const headerObj = {};
    if (metadata) headerObj.__metadata__ = metadata;
    const chunks = [];
    for (const e of entries) {
        const raw = new Uint8Array(e.data.buffer, e.data.byteOffset, e.data.byteLength);
        const start = offset;
        offset += raw.byteLength;
        headerObj[e.name] = { dtype: e.dtype, shape: e.shape, data_offsets: [start, offset] };
        chunks.push(raw);
    }
    const headerBytes = new TextEncoder().encode(JSON.stringify(headerObj));
    const padLen = (8 - (headerBytes.length % 8)) % 8;
    const totalHeader = headerBytes.length + padLen;
    const out = new Uint8Array(8 + totalHeader + offset);
    const dv = new DataView(out.buffer);
    dv.setBigUint64(0, BigInt(totalHeader), true);
    out.set(headerBytes, 8);
    for (let i = 0; i < padLen; i++) out[8 + headerBytes.length + i] = 0x20;
    let pos = 8 + totalHeader;
    for (const c of chunks) {
        out.set(c, pos);
        pos += c.byteLength;
    }
    return out;
}

t.test("Tensor lifecycle, dtypes, fromNDArray, quantize/dequantize, matmul/matmulInto, kernel", async (a) => {
    const kTier = NN.kernel();
    a.ok(["scalar", "neon", "neon+dotprod", "avx2", "avx2+vnni", "avx512"].includes(kTier));

    const dtypes = ["f32", "f16", "bf16", "i8", "q8_0", "q4_0"];
    const rng = makeRng(9201);
    for (const dt of dtypes) {
        const z = new NN.Tensor([2, 32], dt);
        a.eq(z.dtype, dt);
        a.deep(z.shape, [2, 32]);
        a.eq(z.size, 64);
        a.ok(z.byteLength > 0);
        const raw = z.toBytes();
        a.eq(raw.byteLength, z.byteLength);
        const z2 = NN.Tensor.fromBytes(raw, [2, 32], dt);
        a.deep(z2.toBytes(), raw);
        z2.dispose();
        z.close();
        a.eq(z.closed, true);

        const vals = new Float32Array(64);
        for (let i = 0; i < 64; i++) vals[i] = dt === "i8" ? (i % 15) - 7 : (rng.float() * 4 - 2);
        const tf = NN.Tensor.from(vals, [2, 32], dt);
        const back = tf.toFloat32Array();
        a.eq(back.length, 64);
        const deq = await NN.dequantize(tf);
        a.eq(deq.dtype, "f32");
        a.deep(deq.toFloat32Array(), back);
        deq.close();
        tf.close();
        tr.hitN("roundtrip", 12, "Tensor:" + dt);
    }

    const nd = M.NDArray.from([[1, 2, 3], [4, 5, 6]], "float32");
    const ndT = nd.transpose();
    const tFromNd = NN.Tensor.fromNDArray(ndT, "f32");
    a.deep(tFromNd.shape, [3, 2]);
    a.deep(Array.from(tFromNd.toFloat32Array()), [1, 4, 2, 5, 3, 6]);
    tFromNd.close();

    const iters = sanScale(40, 15);
    for (let i = 0; i < iters; i++) {
        const m = 1 + rng.int(6);
        const k = 32;
        const n = 1 + rng.int(6);
        const aArr = new Float32Array(m * k);
        const bArr = new Float32Array(n * k);
        for (let j = 0; j < aArr.length; j++) aArr[j] = rng.float() * 2 - 1;
        for (let j = 0; j < bArr.length; j++) bArr[j] = rng.float() * 2 - 1;

        const tA = NN.Tensor.from(aArr, [m, k], "f32");
        const tB = NN.Tensor.from(bArr, [n, k], "f32");
        const prod = await NN.matmul(tA, tB, { transA: false, transB: true, alpha: 1.5, threads: 1 });
        const pOut = prod.toFloat32Array();
        for (let r = 0; r < m; r++) {
            for (let c = 0; c < n; c++) {
                let s = 0;
                for (let p = 0; p < k; p++) s += aArr[r * k + p] * bArr[c * k + p];
                a.near(pOut[r * n + c], 1.5 * s, 1e-3);
            }
        }
        prod.close();

        const tOut = NN.Tensor.from(new Float32Array(m * n).fill(2), [m, n], "f32");
        const resInto = await NN.matmulInto(tOut, tA, tB, { transB: true, alpha: 1, beta: 0.5 });
        a.eq(resInto, tOut);
        const outVals = tOut.toFloat32Array();
        for (let r = 0; r < m; r++) {
            for (let c = 0; c < n; c++) {
                let s = 0;
                for (let p = 0; p < k; p++) s += aArr[r * k + p] * bArr[c * k + p];
                a.near(outVals[r * n + c], s + 1, 1e-3);
            }
        }
        tOut.close();

        if (i < 6) {
            const q8 = await NN.quantize(tB, "q8_0");
            const q4 = await NN.quantize(tB, "q4_0");
            const p8 = await NN.matmul(tA, q8, { transB: true });
            const p4 = await NN.matmul(tA, q4, { transB: true });
            a.deep(p8.shape, [m, n]);
            a.deep(p4.shape, [m, n]);
            q8.close();
            q4.close();
            p8.close();
            p4.close();
        }
        tA.close();
        tB.close();
        tr.hitN("random", 8, "matmul");
    }
});

t.test("SafeTensors, BertEncoder, CrossEncoder synthetic end-to-end", async (a) => {
    const H = 32;
    const I = 64;
    const V = 64;
    const P = 32;
    const L = 2;
    const rng = makeRng(9202);
    const f32 = (n, scale = 0.05) => {
        const arr = new Float32Array(n);
        for (let i = 0; i < n; i++) arr[i] = (rng.float() * 2 - 1) * scale;
        return arr;
    };
    const ones = (n) => new Float32Array(n).fill(1);
    const zeros = (n) => new Float32Array(n);

    const entries = [
        { name: "bert.embeddings.word_embeddings.weight", dtype: "F32", shape: [V, H], data: f32(V * H) },
        { name: "bert.embeddings.position_embeddings.weight", dtype: "F32", shape: [P, H], data: f32(P * H) },
        { name: "bert.embeddings.token_type_embeddings.weight", dtype: "F32", shape: [2, H], data: f32(2 * H) },
        { name: "bert.embeddings.LayerNorm.weight", dtype: "F32", shape: [H], data: ones(H) },
        { name: "bert.embeddings.LayerNorm.bias", dtype: "F32", shape: [H], data: zeros(H) },
        { name: "bert.encoder.layer.0.attention.self.query.weight", dtype: "F32", shape: [H, H], data: f32(H * H) },
        { name: "bert.encoder.layer.0.attention.self.query.bias", dtype: "F32", shape: [H], data: zeros(H) },
        { name: "bert.encoder.layer.0.attention.self.key.weight", dtype: "F32", shape: [H, H], data: f32(H * H) },
        { name: "bert.encoder.layer.0.attention.self.key.bias", dtype: "F32", shape: [H], data: zeros(H) },
        { name: "bert.encoder.layer.0.attention.self.value.weight", dtype: "F32", shape: [H, H], data: f32(H * H) },
        { name: "bert.encoder.layer.0.attention.self.value.bias", dtype: "F32", shape: [H], data: zeros(H) },
        { name: "bert.encoder.layer.0.attention.output.dense.weight", dtype: "F32", shape: [H, H], data: f32(H * H) },
        { name: "bert.encoder.layer.0.attention.output.dense.bias", dtype: "F32", shape: [H], data: zeros(H) },
        { name: "bert.encoder.layer.0.attention.output.LayerNorm.weight", dtype: "F32", shape: [H], data: ones(H) },
        { name: "bert.encoder.layer.0.attention.output.LayerNorm.bias", dtype: "F32", shape: [H], data: zeros(H) },
        { name: "bert.encoder.layer.0.intermediate.dense.weight", dtype: "F32", shape: [I, H], data: f32(I * H) },
        { name: "bert.encoder.layer.0.intermediate.dense.bias", dtype: "F32", shape: [I], data: zeros(I) },
        { name: "bert.encoder.layer.0.output.dense.weight", dtype: "F32", shape: [H, I], data: f32(H * I) },
        { name: "bert.encoder.layer.0.output.dense.bias", dtype: "F32", shape: [H], data: zeros(H) },
        { name: "bert.encoder.layer.0.output.LayerNorm.weight", dtype: "F32", shape: [H], data: ones(H) },
        { name: "bert.encoder.layer.0.output.LayerNorm.bias", dtype: "F32", shape: [H], data: zeros(H) },
        { name: "bert.pooler.dense.weight", dtype: "F32", shape: [H, H], data: f32(H * H) },
        { name: "bert.pooler.dense.bias", dtype: "F32", shape: [H], data: zeros(H) },
        { name: "classifier.weight", dtype: "F32", shape: [L, H], data: f32(L * H) },
        { name: "classifier.bias", dtype: "F32", shape: [L], data: zeros(L) },
        { name: "extra_i64", dtype: "I64", shape: [2], data: new BigInt64Array([1n, 2n]) }
    ];

    const stPath = new F.Path(tmpDir).join("tiny_bert.safetensors").toString();
    F.writeFile(stPath, buildSafetensors(entries, { format: "pt", arch: "tiny-bert" }));

    const st = await NN.loadSafetensors(stPath, { copy: false });
    a.eq(st.names.length, entries.length);
    a.eq(st.metadata.format, "pt");
    a.ok(st.byteLength > 0);
    a.eq(st.has("classifier.weight"), true);
    a.eq(st.has("missing"), false);
    a.eq(st.info("missing"), undefined);
    a.deep(st.info("extra_i64").shape, [2]);
    a.eq(st.info("extra_i64").dtype, "I64");
    a.throws(() => st.get("extra_i64"), TypeError);
    a.throws(() => st.get("missing"), RangeError);
    const allT = st.tensors();
    a.ok(allT["classifier.weight"] instanceof NN.Tensor);
    const w0 = st.get("classifier.weight");
    a.deep(w0.shape, [L, H]);
    w0.close();

    const cfg = {
        hidden_size: H,
        num_hidden_layers: 1,
        num_attention_heads: 2,
        intermediate_size: I,
        vocab_size: V,
        max_position_embeddings: P,
        type_vocab_size: 2,
        layer_norm_eps: 1e-12,
        hidden_act: "gelu",
        num_labels: L
    };

    for (const wMode of ["native", "f32", "f16", "q8_0", "q4_0"]) {
        const enc = await NN.BertEncoder.create(st, cfg, { weights: wMode });
        a.eq(enc.dim, H);
        a.eq(enc.maxSequence, P);
        a.eq(enc.layers, 1);
        a.eq(enc.vocabSize, V);

        const e1 = await enc.embed(new Uint32Array([1, 5, 10, 2]), { pooling: "mean", normalize: true, threads: 1 });
        a.eq(e1.length, H);
        let n2 = 0;
        for (let i = 0; i < H; i++) n2 += e1[i] * e1[i];
        a.near(Math.sqrt(n2), 1, 1e-4);
        a.ok(enc.workBytes > 0);

        const e2 = await enc.embed([[1, 2, 3], [4, 5]], { pooling: "cls", normalize: false, tokenTypeIds: [[0, 0, 1], [0, 1]] });
        a.eq(e2.length, 2 * H);
        enc.close();
        a.eq(enc.closed, true);
        tr.hitN("roundtrip", 12, "BertEncoder:" + wMode);
    }

    const ce = await NN.CrossEncoder.create(st, cfg, { prefix: "bert." });
    a.eq(ce.labels, L);
    a.eq(ce.maxSequence, P);
    const rawLogits = await ce.score([[1, 2, 3], [4, 5, 6, 7]], { activation: "none" });
    const sigScores = await ce.score([[1, 2, 3], [4, 5, 6, 7]], { activation: "sigmoid" });
    a.eq(rawLogits.length, 2 * L);
    a.eq(sigScores.length, 2 * L);
    for (let i = 0; i < rawLogits.length; i++) {
        a.near(sigScores[i], 1 / (1 + Math.exp(-rawLogits[i])), 1e-5);
    }
    a.ok(ce.workBytes > 0);
    await ce[Symbol.asyncDispose]();

    const stCopy = await NN.loadSafetensors(stPath, { copy: true });
    a.eq(stCopy.names.length, entries.length);
    stCopy.close();
    st.close();
    tr.hitN("roundtrip", 30, "SafeTensors/CrossEncoder");
});

t.test("error matrix for Tensor, matmul, SafeTensors, BertEncoder", async (a) => {
    a.throws(() => new NN.Tensor([-1]), RangeError);
    a.throws(() => new NN.Tensor([10], "q8_0"), RangeError);
    a.throws(() => new NN.Tensor([4], "bad"), RangeError);
    a.throws(() => NN.Tensor.from([1, 2, 3], [2, 2]), RangeError);
    a.throws(() => NN.Tensor.from([NaN, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], [32], "q8_0"), RangeError);
    a.throws(() => NN.Tensor.fromBytes(new Uint8Array(3), [1], "f32"), RangeError);
    a.throws(() => NN.Tensor.fromNDArray("nope"), TypeError);

    const t1 = new NN.Tensor([2, 3], "f32");
    const t2 = new NN.Tensor([2, 4], "f32");
    await a.rejects(NN.matmul(t1, t2), RangeError);
    await a.rejects(NN.matmul(t1, t1, { transB: true, bogus: 1 }), TypeError);
    await a.rejects(NN.matmulInto(t1, t1, t1), TypeError);
    await a.rejects(NN.loadSafetensors(new F.Path(tmpDir).join("nope.safetensors").toString()), Error);
    t1.close();
    t2.close();
    tr.hitN("error", 20, "nn.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
