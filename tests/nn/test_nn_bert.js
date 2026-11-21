// covers: contract dyna:nn.BertEncoder dyna:nn.CrossEncoder dyna:nn.loadSafetensors dyna:nlp.Tokenizer.encodeBatchFull c:src/modules/nn/nn-bert.c c:src/modules/nn/nn-safetensors.c c:src/core/tensork/tensork-bert.c c:src/core/tensork/tensork-st.c -- safetensors loading and BERT embeddings
// flags: --test-hooks
// ORACLE: an independent fp64 BERT written in this file (embeddings, post-LN layers, full-matrix softmax attention with key
// masks, erf or tanh GELU, mean/CLS pooling, L2 normalisation) over the same random weights written to a real .safetensors
// file with Hugging Face tensor names. Every file is built here; the real all-MiniLM-L6-v2 is test_nn_minilm.js (it replaced
// a case here that waited for a hand-made reference.json).
// CrossEncoder: the same fp64 encoder's first token through tanh(pooler) and the classifier written here (transformers BertPooler and
// BertForSequenceClassification). The published ms-marco scores are checked only when its files are under $DYNA_UGC (else a counted skip).
import { suite } from "../lib/kit.js";
import { loadSafetensors, SafeTensors, BertEncoder, CrossEncoder, Tensor, matmul, matmulInto } from "dyna:nn";
import { Tokenizer } from "dyna:nlp";
import { getEnv } from "dyna:sys";
import * as file from "dyna:file";
import { reseed, rnd, vec, makeWeights, safetensorsBytes, TINY_CONFIG } from "../lib/nn-fixture.js";

const t = suite("test_nn_bert");
// weights and the writer live in tests/lib/nn-fixture.js

const CFG = TINY_CONFIG;
const CFG32 = { ...CFG, hidden_size: 32, intermediate_size: 64, num_hidden_layers: 1 };

function reference(W, cfg, ids, mask, types, { pooling = "mean", normalize = true } = {}) {
    const H = cfg.hidden_size, I = cfg.intermediate_size, nh = cfg.num_attention_heads, dh = H / nh, S = ids.length;
    const g = (n) => W[n].data;
    const ln = (v, gm, bt) => {
        let m = 0, vr = 0;
        for (const x of v) m += x;
        m /= v.length;
        for (const x of v) vr += (x - m) ** 2;
        vr /= v.length;
        return v.map((x, i) => ((x - m) / Math.sqrt(vr + cfg.layer_norm_eps)) * gm[i] + bt[i]);
    };
    const lin = (x, w, b, out, inn) => {
        const y = new Array(out);
        for (let o = 0; o < out; o++) {
            let s = b[o];
            for (let i = 0; i < inn; i++) s += x[i] * w[o * inn + i];
            y[o] = s;
        }
        return y;
    };
    const erf = (x) => {
        let s = x < 0 ? -1 : 1, a = Math.abs(x), t = 1 / (1 + 0.5 * a);
        const r = t * Math.exp(-a * a - 1.26551223 + t * (1.00002368 + t * (0.37409196 + t * (0.09678418 + t * (-0.18628806 + t * (0.27886807 + t * (-1.13520398 + t * (1.48851587 + t * (-0.82215223 + t * 0.17087277)))))))));
        return s * (1 - r);
    };
    const gelu = (u) => (cfg.hidden_act === "gelu" ? 0.5 * u * (1 + erf(u / Math.SQRT2)) : 0.5 * u * (1 + Math.tanh(Math.sqrt(2 / Math.PI) * (u + 0.044715 * u ** 3))));
    let x = ids.map((id, t) => {
        const v = Array.from({ length: H }, (_, d) => g("embeddings.word_embeddings.weight")[id * H + d] + g("embeddings.position_embeddings.weight")[t * H + d] + g("embeddings.token_type_embeddings.weight")[(types ? types[t] : 0) * H + d]);
        return ln(v, g("embeddings.LayerNorm.weight"), g("embeddings.LayerNorm.bias"));
    });
    for (let l = 0; l < cfg.num_hidden_layers; l++) {
        const p = "encoder.layer." + l + ".";
        const Q = x.map((r) => lin(r, g(p + "attention.self.query.weight"), g(p + "attention.self.query.bias"), H, H));
        const K = x.map((r) => lin(r, g(p + "attention.self.key.weight"), g(p + "attention.self.key.bias"), H, H));
        const V = x.map((r) => lin(r, g(p + "attention.self.value.weight"), g(p + "attention.self.value.bias"), H, H));
        const ctx = x.map(() => new Array(H).fill(0));
        for (let h = 0; h < nh; h++)
            for (let i = 0; i < S; i++) {
                const sc = [];
                for (let j = 0; j < S; j++) {
                    let s = 0;
                    for (let d = 0; d < dh; d++) s += Q[i][h * dh + d] * K[j][h * dh + d];
                    sc.push(!mask || mask[j] ? s / Math.sqrt(dh) : -Infinity);
                }
                const mx = Math.max(...sc);
                const e = sc.map((s) => (mx === -Infinity ? 0 : Math.exp(s - mx)));
                const den = e.reduce((p0, q) => p0 + q, 0);
                for (let d = 0; d < dh; d++) {
                    let a = 0;
                    for (let j = 0; j < S; j++) a += e[j] * V[j][h * dh + d];
                    ctx[i][h * dh + d] = den > 0 ? a / den : 0;
                }
            }
        x = x.map((r, i) => {
            const o = lin(ctx[i], g(p + "attention.output.dense.weight"), g(p + "attention.output.dense.bias"), H, H);
            return ln(r.map((v, d) => v + o[d]), g(p + "attention.output.LayerNorm.weight"), g(p + "attention.output.LayerNorm.bias"));
        });
        x = x.map((r) => {
            const u = lin(r, g(p + "intermediate.dense.weight"), g(p + "intermediate.dense.bias"), I, H).map(gelu);
            const o = lin(u, g(p + "output.dense.weight"), g(p + "output.dense.bias"), H, I);
            return ln(r.map((v, d) => v + o[d]), g(p + "output.LayerNorm.weight"), g(p + "output.LayerNorm.bias"));
        });
    }
    let out = new Array(H).fill(0);
    if (pooling === "cls") out = x[0].slice();
    else {
        let c = 0;
        for (let i = 0; i < S; i++)
            if (!mask || mask[i]) {
                c++;
                for (let d = 0; d < H; d++) out[d] += x[i][d];
            }
        out = out.map((v) => (c ? v / c : 0));
    }
    if (normalize) {
        const nrm = Math.max(Math.sqrt(out.reduce((p, q) => p + q * q, 0)), 1e-12);
        out = out.map((v) => v / nrm);
    }
    return out;
}

let dir;
const paths = {};
async function fixture() {
    if (dir) return;
    dir = file.makeTempDir("nn_bert_");
    reseed(777);
    const W = makeWeights(CFG);
    globalThis.__W = W;
    const w = (name, bytes) => {
        paths[name] = String(dir) + "/" + name;
        file.writeFile(paths[name], bytes);
    };
    w("model.safetensors", safetensorsBytes(W, { format: "pt", note: "tiny é" }));
    const pref = {};
    for (const k of Object.keys(W)) pref["bert." + k] = W[k];
    w("prefixed.safetensors", safetensorsBytes(pref, null, 16));
    const gm = makeWeights(CFG, { gamma: true });
    globalThis.__WG = gm;
    w("gamma.safetensors", safetensorsBytes(gm, null));
    w("copy.safetensors", safetensorsBytes(W, null, 3));
    globalThis.__W32 = makeWeights(CFG32);
    w("q32.safetensors", safetensorsBytes(globalThis.__W32, null));
}
t.after(() => {
    if (dir) file.removeAll(dir);
});

const close = (a, got, want, tol, label) => {
    let md = 0;
    for (let i = 0; i < want.length; i++) md = Math.max(md, Math.abs(got[i] - want[i]));
    a.ok(md <= tol, label + ": max difference " + md + " (tolerance " + tol + ")");
};
const cosine = (u, v) => {
    let ab = 0, aa = 0, bb = 0;
    for (let i = 0; i < v.length; i++) {
        ab += u[i] * v[i];
        aa += u[i] * u[i];
        bb += v[i] * v[i];
    }
    return ab / Math.sqrt(aa * bb);
};

t.test("loadSafetensors: names, info, metadata, aliasing tensors", async (a) => {
    await fixture();
    const st = await loadSafetensors(paths["model.safetensors"]);
    a.ok(st instanceof SafeTensors);
    const W = globalThis.__W, names = Object.keys(W);
    a.deep([...st.names].sort(), [...names].sort());
    a.eq(JSON.stringify({ ...st.metadata }), JSON.stringify({ format: "pt", note: "tiny é" }));
    a.eq(Object.getPrototypeOf(st.metadata), null);
    a.ok(st.byteLength > 1000);
    a.ok(st.has("embeddings.word_embeddings.weight") && !st.has("nope"));
    const info = st.info("encoder.layer.1.output.dense.weight");
    a.deep(info, { dtype: "F32", shape: [16, 32], byteLength: 16 * 32 * 4 });
    a.eq(st.info("nope"), undefined);
    const tn = st.get("encoder.layer.0.attention.self.query.weight");
    a.deep(tn.shape, [16, 16]);
    a.eq(tn.dtype, "f32");
    close(a, tn.toFloat32Array(), W["encoder.layer.0.attention.self.query.weight"].data, 0, "values");
    const all = st.tensors();
    a.eq(Object.keys(all).length, names.length);
    a.eq(Object.getPrototypeOf(all), null);
    a.throws(() => st.get("nope"), RangeError);
    a.throws(() => st.get(5), TypeError);
    a.throws(() => st.has(), TypeError);
    a.throws(() => new SafeTensors(), TypeError);
    st.close();
    a.eq(st.closed, true);
    a.deep(tn.shape, [16, 16], "a tensor outlives the file object");
    close(a, tn.toFloat32Array(), W["encoder.layer.0.attention.self.query.weight"].data, 0, "values after close");
    a.throws(() => st.names, TypeError, "a closed SafeTensors refuses use");
});

t.test("aliasing tensors are read-only and usable as matmul inputs", async (a) => {
    await fixture();
    const st = await loadSafetensors(paths["model.safetensors"]);
    const w = st.get("encoder.layer.0.intermediate.dense.weight");
    const x = Tensor.from(vec(3 * 16), [3, 16]);
    const y = await matmul(x, w);
    a.deep(y.shape, [3, 32]);
    const want = new Float64Array(3 * 32);
    for (let i = 0; i < 3; i++)
        for (let j = 0; j < 32; j++) {
            let s = 0;
            for (let p = 0; p < 16; p++) s += x.toFloat32Array()[i * 16 + p] * w.toFloat32Array()[j * 16 + p];
            want[i * 32 + j] = s;
        }
    close(a, y.toFloat32Array(), want, 1e-5, "matmul with an aliasing weight");
    const a32 = Tensor.from(vec(32 * 16), [32, 16]), b16 = Tensor.from(vec(16 * 16), [16, 16]);
    await a.rejects(matmulInto(w, a32, b16), TypeError, "a read-only tensor cannot be an output");
    st.close();
});

t.test("copy mode reads into memory and gives the same tensors", async (a) => {
    await fixture();
    const m = await loadSafetensors(paths["copy.safetensors"]), c = await loadSafetensors(paths["copy.safetensors"], { copy: true });
    a.deep(m.names, c.names);
    a.deep(Array.from(m.get("embeddings.LayerNorm.weight").toFloat32Array()), Array.from(c.get("embeddings.LayerNorm.weight").toFloat32Array()));
    m.close();
    c.close();
});

t.test("loadSafetensors: hostile arguments and files", async (a) => {
    await fixture();
    for (const bad of [undefined, null, 5, {}, [], "", "a\0b"]) await a.rejects(loadSafetensors(bad), TypeError, String(bad));
    await a.rejects(loadSafetensors(paths["model.safetensors"], { nope: 1 }), TypeError, "unknown option");
    await a.rejects(loadSafetensors(paths["model.safetensors"], { copy: "yes" }), TypeError);
    await a.rejects(loadSafetensors(String(dir) + "/missing.safetensors"), Error);
    await a.rejects(loadSafetensors(String(dir)), Error, "a directory");
    const bad = (name, bytes, re) => {
        file.writeFile(String(dir) + "/" + name, bytes);
        return a.rejects(loadSafetensors(String(dir) + "/" + name), SyntaxError, name);
    };
    await bad("short.st", new Uint8Array([1, 2, 3]).buffer.byteLength ? new Uint8Array([1, 2, 3]) : null);
    await bad("zero.st", new Uint8Array(16));
    const good = safetensorsBytes({ x: { shape: [2], data: Float32Array.of(1, 2) } });
    await bad("trunc.st", good.subarray(0, good.length - 1));
    const grow = new Uint8Array(good.length + 4);
    grow.set(good);
    await bad("extra.st", grow);
    const wrongOff = good.slice();
    wrongOff[wrongOff.length - 9] ^= 1;
    file.writeFile(String(dir) + "/ok.st", good);
    const ok = await loadSafetensors(String(dir) + "/ok.st");
    a.deep(Array.from(ok.get("x").toFloat32Array()), [1, 2]);
    ok.close();
    const i64 = safetensorsBytes({ ids: { dtype: "I64", shape: [2], data: new BigInt64Array([1n, 2n]), bytes: new Uint8Array(16) } });
    file.writeFile(String(dir) + "/i64.st", i64);
    const f = await loadSafetensors(String(dir) + "/i64.st");
    a.deep(f.info("ids"), { dtype: "I64", shape: [2], byteLength: 16 });
    a.throws(() => f.get("ids"), TypeError, "i64 has no Tensor");
    a.deep(Object.keys(f.tensors()), [], "tensors() skips unrepresentable dtypes");
    f.close();
});

t.test("BertEncoder: f32 embeddings match the fp64 reference (erf gelu, mean pooling, normalised)", async (a) => {
    await fixture();
    const st = await loadSafetensors(paths["model.safetensors"]), W = globalThis.__W;
    const enc = await BertEncoder.create(st, CFG);
    a.ok(enc instanceof BertEncoder);
    a.eq(enc.dim, 16);
    a.eq(enc.maxSequence, 20);
    a.eq(enc.layers, 2);
    a.eq(enc.vocabSize, 30);
    const ids = [3, 7, 1, 29, 4, 4, 0];
    const got = await enc.embed(Uint32Array.from(ids));
    a.ok(got instanceof Float32Array);
    a.eq(got.length, 16);
    close(a, got, reference(W, CFG, ids), 5e-5, "single sequence");
    a.ok(enc.workBytes > 0);
    const rag = await enc.embed([ids, [5, 6], [9]]);
    a.eq(rag.length, 48);
    close(a, rag.subarray(0, 16), reference(W, CFG, ids), 5e-5, "ragged row 0");
    close(a, rag.subarray(16, 32), reference(W, CFG, [5, 6]), 5e-5, "ragged row 1 (padded, masked)");
    close(a, rag.subarray(32), reference(W, CFG, [9]), 5e-5, "ragged row 2");
    a.eq((await enc.embed([ids, [5, 6]], { batch: 2 })).length, 32, "a matching opts.batch");
    for (const batch of [1, 3]) await a.rejects(enc.embed([ids, [5, 6]], { batch }), RangeError, "a conflicting opts.batch " + batch);
    const flat = await enc.embed(Int32Array.from([3, 7, 1, 5, 6, 7]), { batch: 2 });
    close(a, flat.subarray(0, 16), reference(W, CFG, [3, 7, 1]), 5e-5, "flat batch 0");
    close(a, flat.subarray(16), reference(W, CFG, [5, 6, 7]), 5e-5, "flat batch 1");
    const types = [0, 0, 1, 1, 0, 1, 1], mask = [1, 1, 1, 0, 1, 1, 0];
    const mt = await enc.embed(ids, { attentionMask: mask, tokenTypeIds: types, normalize: false, pooling: "cls" });
    close(a, mt, reference(W, CFG, ids, mask, types, { pooling: "cls", normalize: false }), 5e-5, "cls, masked keys, token types");
    const mm = await enc.embed(ids, { attentionMask: mask, tokenTypeIds: types, threads: 1 });
    close(a, mm, reference(W, CFG, ids, mask, types), 5e-5, "mean over kept tokens, one thread");
    const thr = await enc.embed(ids, { attentionMask: mask, tokenTypeIds: types, threads: 3 });
    a.deep(Array.from(thr), Array.from(mm), "the thread count never changes a bit");
    const none = await enc.embed(ids, { attentionMask: [0, 0, 0, 0, 0, 0, 0] });
    a.ok(Array.from(none).every((v) => v === 0), "an all-masked sequence pools to zeros");
    const big = await enc.embed(Array.from({ length: 70 }, (_, i) => [1 + (i % 28), 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]));
    a.eq(big.length, 70 * 16, "two internal chunks");
    close(a, big.subarray(69 * 16), reference(W, CFG, [1 + (69 % 28), 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]), 5e-5, "last sequence of a chunked batch");
    enc.close();
    st.close();
});

t.test("BertEncoder: tanh gelu, gamma/beta names, 'bert.' prefix, f16 and quantized weights", async (a) => {
    await fixture();
    const W = globalThis.__W, WG = globalThis.__WG, ids = [2, 9, 11, 3];
    const tcfg = { ...CFG, hidden_act: "gelu_new" };
    const st = await loadSafetensors(paths["model.safetensors"]);
    const e1 = await BertEncoder.create(st, tcfg);
    close(a, await e1.embed(ids), reference(W, tcfg, ids), 5e-5, "tanh gelu");
    const e16 = await BertEncoder.create(st, CFG, { weights: "f16" });
    const r = reference(W, CFG, ids);
    a.ok(cosine(await e16.embed(ids), r) > 0.9999, "f16 weights stay within cosine 0.9999");
    await a.rejects(BertEncoder.create(st, CFG, { weights: "q8_0" }), RangeError, "q8_0 needs an input dimension that is a multiple of 32");
    const sq = await loadSafetensors(paths["q32.safetensors"]), r32 = reference(globalThis.__W32, CFG32, ids);
    const e8 = await BertEncoder.create(sq, CFG32, { weights: "q8_0" });
    a.ok(cosine(await e8.embed(ids), r32) > 0.99, "q8_0 weights stay within cosine 0.99");
    const e4 = await BertEncoder.create(sq, CFG32, { weights: "q4_0" });
    a.ok(cosine(await e4.embed(ids), r32) > 0.9, "q4_0 weights stay within cosine 0.9");
    const e32q = await BertEncoder.create(sq, CFG32);
    close(a, await e32q.embed(ids), r32, 5e-5, "hidden 32, one layer");
    e32q.close();
    sq.close();
    const e32 = await BertEncoder.create(st, CFG, { weights: "f32" });
    close(a, await e32.embed(ids), r, 5e-5, "weights f32 equals native for an f32 file");
    for (const e of [e1, e16, e8, e4, e32]) e.close();
    st.close();
    const sp = await loadSafetensors(paths["prefixed.safetensors"]);
    const ep = await BertEncoder.create(sp, CFG);
    close(a, await ep.embed(ids), r, 5e-5, "'bert.' prefix is auto-detected");
    const epe = await BertEncoder.create(sp, CFG, { prefix: "bert." });
    close(a, await epe.embed(ids), r, 5e-5, "explicit prefix");
    await a.rejects(BertEncoder.create(sp, CFG, { prefix: "model." }), RangeError, "a wrong explicit prefix");
    sp.close();
    const sg = await loadSafetensors(paths["gamma.safetensors"]);
    const eg = await BertEncoder.create(sg, CFG);
    const rg = reference({ ...WG, "embeddings.LayerNorm.weight": WG["embeddings.LayerNorm.gamma"], "embeddings.LayerNorm.bias": WG["embeddings.LayerNorm.beta"], ...Object.fromEntries(Object.keys(WG).filter((k) => /LayerNorm\.(gamma|beta)$/.test(k)).map((k) => [k.replace("gamma", "weight").replace("beta", "bias"), WG[k]])) }, CFG, ids);
    close(a, await eg.embed(ids), rg, 5e-5, "gamma/beta LayerNorm names");
    sg.close();
});

t.test("misaligned tensor data embeds like aligned data, and number[] ids go past 2^20", async (a) => {
    await fixture();
    const embed = async (path) => {
        const st = await loadSafetensors(path);
        const enc = await BertEncoder.create(st, CFG);
        const out = Array.from(await enc.embed([3, 5, 7, 9]));
        enc.close();
        return out;
    };
    const want = await embed(paths["model.safetensors"]);
    for (const pad of [1, 2]) {
        const p = String(dir) + "/misaligned_" + pad + ".safetensors";
        file.writeFile(p, safetensorsBytes(globalThis.__W, null, pad));
        a.deep(await embed(p), want, "header padding " + pad);
    }
    const st = await loadSafetensors(paths["model.safetensors"]);
    const enc = await BertEncoder.create(st, CFG);
    let msg = "";
    try { await enc.embed(new Array(2 ** 20 + 1).fill(5)); } catch (e) { msg = e.message; }
    a.ok(msg !== "" && !/ids\.length/.test(msg), "refused for the sequence length, not the array length: " + msg);
    enc.close();
});

t.test("create rejects RoBERTa-family weights: positions start at pad_token_id + 1", async (a) => {
    await fixture();
    const W = headWeights(globalThis.__W, 16, 2, 4107);
    const st = await load(W);
    const why = { name: "RangeError", message: /RoBERTa-family weights are not supported/ };
    for (const model_type of ["roberta", "xlm-roberta", "camembert"]) {
        await a.rejects(BertEncoder.create(st, { ...CFG, model_type }), why, model_type);
        await a.rejects(CrossEncoder.create(st, { ...CFG, model_type }), why, "cross " + model_type);
    }
    for (const model_type of ["bert", undefined, null, 7]) (await BertEncoder.create(st, { ...CFG, model_type })).close();
    await a.rejects(BertEncoder.create(st, { ...CFG, get model_type() { throw new TypeError("sentinel"); } }), { message: "sentinel" });
    st.close();
    for (const prefix of ["roberta.", "0.auto_model.roberta."]) {
        const pst = await load(Object.fromEntries(Object.entries(W).map(([k, v]) => [(k.startsWith("classifier.") ? "" : prefix) + k, v])));
        await a.rejects(BertEncoder.create(pst, CFG, { prefix }), why, "explicit " + prefix);
        await a.rejects(CrossEncoder.create(pst, CFG, { prefix }), why, "cross " + prefix);
        if (prefix === "roberta.") await a.rejects(BertEncoder.create(pst, CFG), why, "auto-detected roberta.");
        pst.close();
    }
});

t.test("BertEncoder.create: configuration and tensor errors", async (a) => {
    await fixture();
    const st = await loadSafetensors(paths["model.safetensors"]);
    for (const bad of [undefined, null, 5, "x", () => 1]) await a.rejects(BertEncoder.create(st, bad), TypeError);
    await a.rejects(BertEncoder.create(st), TypeError);
    await a.rejects(BertEncoder.create({}, CFG), TypeError);
    await a.rejects(BertEncoder.create(st, CFG, { weights: "int4" }), RangeError);
    await a.rejects(BertEncoder.create(st, CFG, { prefix: 5 }), TypeError);
    await a.rejects(BertEncoder.create(st, CFG, { nope: 1 }), TypeError);
    for (const k of ["hidden_size", "num_hidden_layers", "num_attention_heads", "intermediate_size", "vocab_size", "max_position_embeddings"]) {
        const c = { ...CFG };
        delete c[k];
        await a.rejects(BertEncoder.create(st, c), TypeError, "missing " + k);
        await a.rejects(BertEncoder.create(st, { ...CFG, [k]: 0 }), RangeError, k + " = 0");
        await a.rejects(BertEncoder.create(st, { ...CFG, [k]: 1.5 }), RangeError, k + " = 1.5");
        await a.rejects(BertEncoder.create(st, { ...CFG, [k]: "16" }), TypeError, k + " is a string");
    }
    await a.rejects(BertEncoder.create(st, { ...CFG, num_attention_heads: 3 }), RangeError, "hidden % heads");
    await a.rejects(BertEncoder.create(st, { ...CFG, hidden_act: "relu" }), RangeError);
    await a.rejects(BertEncoder.create(st, { ...CFG, hidden_act: 5 }), TypeError);
    await a.rejects(BertEncoder.create(st, { ...CFG, layer_norm_eps: -1 }), RangeError);
    await a.rejects(BertEncoder.create(st, { ...CFG, layer_norm_eps: "x" }), RangeError);
    await a.rejects(BertEncoder.create(st, { ...CFG, vocab_size: 31 }), RangeError, "table rows differ from vocab_size");
    await a.rejects(BertEncoder.create(st, { ...CFG, intermediate_size: 31 }), RangeError, "wrong intermediate size");
    await a.rejects(BertEncoder.create(st, { ...CFG, num_hidden_layers: 3 }), RangeError, "a layer is missing from the file");
    await a.rejects(BertEncoder.create(st, { ...CFG, hidden_size: 32, num_attention_heads: 2 }), RangeError, "wrong hidden size");
    await a.rejects(BertEncoder.create(st, { ...CFG, hidden_size: 17 }), RangeError, "hidden % heads again");
    const only = safetensorsBytes({ x: { shape: [1], data: Float32Array.of(1) } });
    file.writeFile(String(dir) + "/only.st", only);
    const o = await loadSafetensors(String(dir) + "/only.st");
    await a.rejects(BertEncoder.create(o, CFG), RangeError, "no BERT tensors at all");
    o.close();
    const msg = await BertEncoder.create(st, { ...CFG, num_hidden_layers: 3 }).then(() => "", (e) => e.message);
    a.match(msg, /encoder\.layer\.2\./, "the message names the missing tensor");
    a.throws(() => new BertEncoder(), TypeError);
    const cfgProxy = new Proxy({ ...CFG }, { get(t0, k) { return k === "hidden_size" ? 16 : t0[k]; } });
    const ep = await BertEncoder.create(st, cfgProxy);
    ep.close();
    const bad = await loadSafetensors(paths["model.safetensors"]);
    bad.close();
    await a.rejects(BertEncoder.create(bad, CFG), TypeError, "a closed file");
    st.close();
});

t.test("BertEncoder.embed: hostile inputs", async (a) => {
    await fixture();
    const st = await loadSafetensors(paths["model.safetensors"]);
    const enc = await BertEncoder.create(st, CFG);
    for (const bad of [undefined, null, 5, "abc", {}, () => 1, true, Symbol.iterator.description]) await a.rejects(enc.embed(bad), TypeError, String(bad));
    await a.rejects(enc.embed([]), RangeError, "empty batch");
    await a.rejects(enc.embed([[]]), RangeError, "empty sequence");
    await a.rejects(enc.embed([[1], []]), RangeError, "an empty row");
    await a.rejects(enc.embed(Uint32Array.of(30)), RangeError, "id == vocab");
    await a.rejects(enc.embed(Uint32Array.of(1, 30)), RangeError);
    await a.rejects(enc.embed(Int32Array.of(-1)), RangeError, "negative id");
    await a.rejects(enc.embed([1.5]), RangeError, "fractional id");
    await a.rejects(enc.embed([NaN]), RangeError);
    await a.rejects(enc.embed([2 ** 32]), RangeError);
    await a.rejects(enc.embed(new Uint32Array(21)), RangeError, "21 > maxSequence 20");
    await a.rejects(enc.embed(new Uint32Array(20), { batch: 3 }), RangeError, "length not a multiple of batch");
    a.eq((await enc.embed(Float64Array.of(1, 2))).length, 16, "integral float64 ids are accepted");
    await a.rejects(enc.embed(Float64Array.of(1.5)), RangeError, "a fractional float64 id");
    await a.rejects(enc.embed(Float64Array.of(-1)), RangeError, "a negative float64 id");
    await a.rejects(enc.embed(new BigInt64Array(1)), TypeError);
    await a.rejects(enc.embed(new Uint8ClampedArray(1)), TypeError);
    for (const o of [{ batch: 0 }, { batch: 1.5 }, { batch: -1 }, { batch: "1" }, { threads: 0 }, { threads: 257 }, { pooling: "max" }, { pooling: 1 }, { normalize: 1 }, { nope: 1 }, { attentionMask: [1] }, { tokenTypeIds: [0, 0, 0] }, { attentionMask: "ab" }, { tokenTypeIds: Int32Array.of(2, 2) }, { tokenTypeIds: Int32Array.of(-1, 0) }])
        await a.rejects(enc.embed([1, 2], o), Error, JSON.stringify(o));
    await a.rejects(enc.embed([[1, 2], [3]], { attentionMask: [[1, 1], [1, 1]] }), RangeError, "ragged mask rows must match");
    await a.rejects(enc.embed([[1, 2], [3]], { attentionMask: [[1, 1]] }), RangeError, "ragged mask needs one row per sequence");
    a.deep(Array.from(await enc.embed([[1, 2], [3]], { attentionMask: [[1, 0], [1]] })).length, 32);
    let calls = 0;
    const getter = { get length() { calls++; return 2; }, 0: 1, 1: 2 };
    a.eq((await enc.embed(getter)).length, 16);
    a.ok(calls >= 1, "array-likes are read through generic Get");
    const evil = { length: 2, get 0() { throw new URangeErr(); }, 1: 1 };
    class URangeErr extends Error {}
    await a.rejects(enc.embed(evil), URangeErr, "a throwing getter propagates");
    let called = 0;
    const vo = { length: 2, 0: { valueOf() { called++; return 3; } }, 1: 4 };
    await a.rejects(enc.embed(vo), TypeError, "objects are not coerced");
    a.eq(called, 0, "valueOf is never called");
    const px = new Proxy([1, 2, 3], { get(t0, k, r) { return Reflect.get(t0, k, r); } });
    a.eq((await enc.embed(px)).length, 16, "a Proxy array");
    const shrink = new Proxy([1, 2, 3], { get(t0, k) { if (k === "length") return 3; if (k === "1") { t0.length = 0; return 5; } return t0[k]; } });
    await a.rejects(enc.embed(shrink), TypeError, "an array that shrinks while it is read is refused, not read out of bounds");
    const huge = { length: 2 ** 31 };
    await a.rejects(enc.embed(huge), RangeError, "absurd length is refused before reading");
    const buf = new ArrayBuffer(8, { maxByteLength: 64 });
    const u = new Uint32Array(buf);
    u.set([1, 2]);
    buf.resize(4);
    a.eq((await enc.embed(u)).length, 16, "a resized view reads its current length");
    enc.close();
    await a.rejects(enc.embed([1]), TypeError, "closed encoder");
    st.close();
});

t.test("BertEncoder: one call at a time, close and GC while a call runs", async (a) => {
    await fixture();
    const st = await loadSafetensors(paths["model.safetensors"]);
    const enc = await BertEncoder.create(st, CFG);
    const ids = Array.from({ length: 64 }, (_, i) => Array.from({ length: 20 }, (_, j) => (i + j) % 30));
    const p1 = enc.embed(ids);
    await a.rejects(enc.embed([1]), TypeError, "a second call while one is in flight");
    a.throws(() => enc.close(), TypeError, "close while a call runs");
    const r = await p1;
    a.eq(r.length, 64 * 16);
    const again = await enc.embed([1, 2]);
    a.eq(again.length, 16, "usable again");
    let dropped = await BertEncoder.create(st, CFG);
    const p2 = dropped.embed(ids);
    dropped = null;
    gc();
    a.eq((await p2).length, 64 * 16, "an encoder dropped while its call runs lives until the call ends");
    enc.close();
    st.close();
});

t.test("BertEncoder: repeated calls reach a memory plateau", async (a) => {
    await fixture();
    const st = await loadSafetensors(paths["model.safetensors"]);
    const enc = await BertEncoder.create(st, CFG);
    const ids = Array.from({ length: 8 }, (_, i) => Array.from({ length: 12 }, (_, j) => (i * 3 + j) % 30));
    await enc.embed(ids);
    const w0 = enc.workBytes;
    for (let i = 0; i < 300; i++) await enc.embed(ids);
    a.eq(enc.workBytes, w0, "work memory does not grow once warm");
    await enc.embed(ids.slice(0, 2));
    a.eq(enc.workBytes, w0, "a smaller call reuses it");
    enc.close();
    st.close();
});

t.test("f16 and bf16 files: dtypes, aliasing values, and an encoder over half-precision weights", async (a) => {
    await fixture();
    const W = globalThis.__W, ids = [3, 8, 1, 5];
    for (const [sd, td] of [["F16", "f16"], ["BF16", "bf16"]]) {
        const half = {}, rounded = {};
        for (const [k, x] of Object.entries(W)) {
            const tn = Tensor.from(x.data, x.shape, td);
            half[k] = { dtype: sd, shape: x.shape, bytes: tn.toBytes() };
            rounded[k] = { shape: x.shape, data: tn.toFloat32Array() };
        }
        file.writeFile(String(dir) + "/half_" + td + ".safetensors", safetensorsBytes(half, null, 5));
        const st = await loadSafetensors(String(dir) + "/half_" + td + ".safetensors");
        const g = st.get("embeddings.word_embeddings.weight");
        a.eq(g.dtype, td);
        a.deep(Array.from(g.toFloat32Array().subarray(0, 8)), Array.from(rounded["embeddings.word_embeddings.weight"].data.subarray(0, 8)), td + " values");
        a.eq(st.info("embeddings.word_embeddings.weight").dtype, sd);
        const enc = await BertEncoder.create(st, CFG);
        close(a, await enc.embed(ids), reference(rounded, CFG, ids), 3e-5, td + " native weights");
        const e32 = await BertEncoder.create(st, CFG, { weights: "f32" });
        close(a, await e32.embed(ids), reference(rounded, CFG, ids), 3e-5, td + " widened to f32");
        enc.close();
        e32.close();
        st.close();
    }
    const i8 = safetensorsBytes({ q: { dtype: "I8", shape: [4], bytes: Int8Array.of(-128, 5, 0, 127).buffer ? new Uint8Array(Int8Array.of(-128, 5, 0, 127).buffer) : null } });
    file.writeFile(String(dir) + "/i8.safetensors", i8);
    const s8 = await loadSafetensors(String(dir) + "/i8.safetensors");
    a.eq(s8.get("q").dtype, "i8");
    a.deep(Array.from(s8.get("q").toFloat32Array()), [-128, 5, 0, 127]);
    s8.close();
});

t.test("quantized weight formats differ and q4_0 is the coarser one", async (a) => {
    await fixture();
    const sq = await loadSafetensors(paths["q32.safetensors"]), ids = [2, 9, 11, 3, 5];
    const r = reference(globalThis.__W32, CFG32, ids);
    const e8 = await BertEncoder.create(sq, CFG32, { weights: "q8_0" }), e4 = await BertEncoder.create(sq, CFG32, { weights: "q4_0" }), ef = await BertEncoder.create(sq, CFG32, { weights: "f16" });
    const o8 = await e8.embed(ids), o4 = await e4.embed(ids), of = await ef.embed(ids);
    a.ne(JSON.stringify(Array.from(o8)), JSON.stringify(Array.from(o4)), "q8_0 and q4_0 produce different embeddings");
    a.ok(cosine(o4, r) < cosine(o8, r) && cosine(o8, r) < cosine(of, r) + 1e-9, "error order q4_0 > q8_0 > f16");
    for (const e of [e8, e4, ef]) e.close();
    sq.close();
});

t.test("negative ids are refused by name, not as vocabulary overflow", async (a) => {
    await fixture();
    const st = await loadSafetensors(paths["model.safetensors"]);
    const enc = await BertEncoder.create(st, CFG);
    const e = await enc.embed(Int32Array.of(-1)).then(() => null, (x) => x);
    a.ok(e instanceof RangeError && /integer in \[0, 2\^32\)/.test(e.message), String(e && e.message));
    const e2 = await enc.embed(Uint32Array.of(30)).then(() => null, (x) => x);
    a.ok(e2 instanceof RangeError && /vocabulary/.test(e2.message), String(e2 && e2.message));
    enc.close();
    st.close();
});

function headWeights(W, H, labels, seed) {
    reseed(seed);
    return {
        ...W,
        "pooler.dense.weight": { shape: [H, H], data: vec(H * H, -0.25, 0.25) },
        "pooler.dense.bias": { shape: [H], data: vec(H, -0.3, 0.3) },
        "classifier.weight": { shape: [labels, H], data: vec(labels * H, -0.25, 0.25) },
        "classifier.bias": { shape: [labels], data: vec(labels, -0.6, 0.6) },
    };
}
const hfNames = (W) => Object.fromEntries(Object.entries(W).map(([k, v]) => [k.startsWith("classifier.") ? k : "bert." + k, v]));
let headFiles = 0;
async function load(tensors) {
    await fixture();
    const p = String(dir) + "/head" + headFiles++ + ".safetensors";
    file.writeFile(p, safetensorsBytes(tensors, { format: "pt" }));
    return loadSafetensors(p);
}

function refScore(W, cfg, ids, mask, types, sigmoid) {
    const h0 = reference(W, cfg, ids, mask, types, { pooling: "cls", normalize: false });
    const H = cfg.hidden_size;
    const dense = (x, name) => {
        const w = W[name + ".weight"].data, b = W[name + ".bias"].data;
        return Array.from({ length: b.length }, (_, o) => x.reduce((s, v, i) => s + v * w[o * x.length + i], b[o]));
    };
    const pooled = dense(h0, "pooler.dense").map(Math.tanh);
    if (pooled.length !== H) throw new Error("bad reference head");
    const z = dense(pooled, "classifier");
    return sigmoid ? z.map((v) => 1 / (1 + Math.exp(-v))) : z;
}
const logitsClose = (a, got, wants, label) => {
    const L = wants[0].length;
    a.eq(got.length, wants.length * L, label + ": batch x labels");
    wants.forEach((w, i) => close(a, got.subarray(i * L, (i + 1) * L), w, 5e-5, label + " row " + i));
};

t.test("CrossEncoder: logits match the fp64 head over the fp64 encoder (HF and root tensor names)", async (a) => {
    await fixture();
    const W = headWeights(globalThis.__W, 16, 3, 4101);
    const rows = [[3, 7, 1, 29, 4, 4, 0], [5, 6], [9], [2, 8, 8, 1, 17]];
    const types = [[0, 0, 0, 1, 1, 1, 1], [0, 1], [0], [0, 0, 1, 1, 1]];
    for (const [layout, tensors, opts] of [["bert. prefix", hfNames(W), undefined], ["no prefix", W, undefined], ["explicit prefix", hfNames(W), { prefix: "bert." }]]) {
        const st = await load(tensors);
        const enc = await CrossEncoder.create(st, CFG, opts);
        a.ok(enc instanceof CrossEncoder && !(enc instanceof BertEncoder), layout);
        a.eq(enc.labels, 3);
        a.eq(enc.maxSequence, 20);
        a.eq(enc.closed, false);
        const got = await enc.score(rows, { tokenTypeIds: types });
        a.ok(got instanceof Float32Array);
        logitsClose(a, got, rows.map((r, i) => refScore(W, CFG, r, null, types[i], false)), layout + ", ragged with segments");
        logitsClose(a, await enc.score(rows), rows.map((r) => refScore(W, CFG, r, null, null, false)), layout + ", segments default to 0");
        logitsClose(a, await enc.score(rows, { tokenTypeIds: types, activation: "none" }), rows.map((r, i) => refScore(W, CFG, r, null, types[i], false)), layout + ", activation none");
        logitsClose(a, await enc.score(rows, { tokenTypeIds: types, activation: "sigmoid" }), rows.map((r, i) => refScore(W, CFG, r, null, types[i], true)), layout + ", sigmoid");
        a.deep(Array.from(await enc.score(rows, { tokenTypeIds: types, threads: 3 })), Array.from(await enc.score(rows, { tokenTypeIds: types, threads: 1 })), "thread count never changes a bit");
        const flat = [3, 7, 1, 5, 6, 7], mask = [0, 1, 1, 1, 1, 0], ty = Uint8Array.of(0, 0, 1, 0, 1, 1);
        logitsClose(a, await enc.score(Int32Array.from(flat), { batch: 2, attentionMask: Uint8Array.from(mask), tokenTypeIds: ty }),
            [refScore(W, CFG, flat.slice(0, 3), mask.slice(0, 3), [0, 0, 1], false), refScore(W, CFG, flat.slice(3), mask.slice(3), [0, 1, 1], false)], layout + ", flat batch, first key masked");
        const many = Array.from({ length: 70 }, (_, i) => [1 + (i % 28), 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]);
        const big = await enc.score(many);
        a.eq(big.length, 70 * 3);
        close(a, big.subarray(69 * 3), refScore(W, CFG, many[69], null, null, false), 5e-5, "last row of a two-chunk batch");
        close(a, big.subarray(64 * 3, 65 * 3), refScore(W, CFG, many[64], null, null, false), 5e-5, "first row of the second chunk");
        const w0 = enc.workBytes;
        a.ok(w0 > 0);
        for (let i = 0; i < 200; i++) await enc.score(rows);
        a.eq(enc.workBytes, w0, "work memory does not grow once warm");
        enc.close();
        a.eq(enc.closed, true);
        await a.rejects(enc.score([1]), TypeError, "closed classifier");
        a.throws(() => enc.labels, TypeError);
        st.close();
    }
});

t.test("CrossEncoder: one label, f16 head file, converted and quantized encoder weights", async (a) => {
    await fixture();
    const W = headWeights(globalThis.__W32, 32, 1, 4102), ids = [2, 9, 11, 3, 5], types = [0, 0, 0, 1, 1];
    const want = refScore(W, CFG32, ids, null, types, false);
    const st = await load(hfNames(W));
    const f32 = await CrossEncoder.create(st, CFG32);
    a.eq(f32.labels, 1);
    close(a, await f32.score(ids, { tokenTypeIds: types }), want, 5e-5, "one label");
    for (const [weights, tol] of [["f32", 5e-5], ["f16", 2e-2], ["q8_0", 0.1], ["q4_0", 1]]) {
        const e = await CrossEncoder.create(st, CFG32, { weights });
        const got = await e.score(ids, { tokenTypeIds: types });
        close(a, got, want, tol, weights + " encoder weights, float head");
        e.close();
    }
    f32.close();
    st.close();
    const half = {}, rounded = {};
    for (const [k, x] of Object.entries(W)) {
        const tn = Tensor.from(x.data, x.shape, "f16");
        half[k] = { dtype: "F16", shape: x.shape, bytes: tn.toBytes() };
        rounded[k] = { shape: x.shape, data: tn.toFloat32Array() };
    }
    const sh = await load(hfNames(half));
    const eh = await CrossEncoder.create(sh, CFG32);
    close(a, await eh.score(ids, { tokenTypeIds: types }), refScore(rounded, CFG32, ids, null, types, false), 5e-5, "f16 file: encoder, pooler and classifier");
    eh.close();
    sh.close();
});

t.test("CrossEncoder.create: labels limits, head tensor errors, config cross-checks", async (a) => {
    await fixture();
    const W = headWeights(globalThis.__W, 16, 2, 4103);
    const withHead = async (change) => {
        const T = { ...W };
        change(T);
        return load(T);
    };
    const zeros = (shape) => ({ shape, data: new Float32Array(shape.reduce((p, q) => p * q, 1)) });
    const wide = await load(headWeights(globalThis.__W, 16, 4096, 4104));
    const ew = await CrossEncoder.create(wide, CFG);
    a.eq(ew.labels, 4096);
    const one = await ew.score([[1, 2, 3]]);
    a.eq(one.length, 4096);
    close(a, one, refScore(headWeights(globalThis.__W, 16, 4096, 4104), CFG, [1, 2, 3], null, null, false), 5e-5, "4096 labels");
    ew.close();
    wide.close();
    const refused = async (change, re, label) => {
        const st = await withHead(change);
        const e = await CrossEncoder.create(st, CFG).then(() => null, (x) => x);
        a.ok(e instanceof RangeError && re.test(e.message) && /^CrossEncoder\.create: /.test(e.message), label + ": " + (e && e.message));
        st.close();
    };
    await refused((T) => (T["classifier.weight"] = zeros([4097, 16])), /1 to 4096 labels/, "4097 labels");
    await refused((T) => (T["classifier.weight"] = zeros([0, 16])), /1 to 4096 labels/, "0 labels");
    await refused((T) => (T["classifier.weight"] = zeros([32])), /1 to 4096 labels/, "rank 1");
    await refused((T) => (T["classifier.weight"] = zeros([2, 15])), /classifier\.weight' has the wrong shape/, "wrong width");
    await refused((T) => (T["classifier.bias"] = zeros([3])), /classifier\.bias' has the wrong shape/, "bias length");
    await refused((T) => (T["classifier.weight"] = { dtype: "I8", shape: [2, 16], bytes: new Uint8Array(32) }), /dtype I8/, "integer classifier");
    await refused((T) => (T["pooler.dense.weight"] = zeros([16, 8])), /pooler\.dense\.weight' has the wrong shape/, "pooler shape");
    await refused((T) => (T["pooler.dense.bias"] = zeros([15])), /pooler\.dense\.bias' has the wrong shape/, "pooler bias");
    for (const name of ["pooler.dense.weight", "pooler.dense.bias", "classifier.weight", "classifier.bias"])
        await refused((T) => delete T[name], new RegExp(name.replace(/\./g, "\\.") + "' is missing"), "missing " + name);
    const prefixedCls = await load(Object.fromEntries(Object.entries(W).map(([k, v]) => ["bert." + k, v])));
    await a.rejects(CrossEncoder.create(prefixedCls, CFG), RangeError, "the classifier is read outside the bert. prefix");
    prefixedCls.close();
    const nested = await load(Object.fromEntries(Object.entries(W).map(([k, v]) => [(k.startsWith("classifier.") ? "x." : "x.bert.") + k, v])));
    const en = await CrossEncoder.create(nested, CFG, { prefix: "x.bert." });
    close(a, await en.score([1, 2]), refScore(W, CFG, [1, 2], null, null, false), 5e-5, "classifier at the prefix minus a trailing bert.");
    en.close();
    nested.close();
    const other = headWeights(globalThis.__W, 16, 2, 4199);
    const named = await load({ ...Object.fromEntries(Object.entries(W).map(([k, v]) => ["enc." + k, v])), "classifier.weight": other["classifier.weight"], "classifier.bias": other["classifier.bias"] });
    const eo = await CrossEncoder.create(named, CFG, { prefix: "enc." });
    close(a, await eo.score([1, 2]), refScore(W, CFG, [1, 2], null, null, false), 5e-5, "a prefix without a trailing bert. holds the classifier too, not the root");
    eo.close();
    named.close();
    const msg = await load(W);
    await a.rejects(CrossEncoder.create(msg, { ...CFG, hidden_act: "silu" }).catch((e) => { a.match(e.message, /hidden_act "silu" is not supported/); throw e; }), RangeError);
    msg.close();

    const st = await load(W);
    const labelled = { ...CFG, num_labels: 2, id2label: { 0: "LABEL_0", 1: "LABEL_1" } };
    for (const cfg of [{ ...CFG, num_labels: null }, labelled, { ...CFG, num_labels: 2 }, { ...CFG, id2label: { 0: "a", 1: "b" } }, { ...CFG, id2label: null }, { ...CFG, position_embedding_type: "absolute" }, { ...CFG, position_embedding_type: null }])
        (await CrossEncoder.create(st, cfg)).close();
    for (const [cfg, kind] of [[{ ...CFG, num_labels: 1 }, RangeError], [{ ...CFG, num_labels: 3 }, RangeError], [{ ...CFG, num_labels: 0 }, RangeError], [{ ...CFG, num_labels: 4097 }, RangeError], [{ ...CFG, num_labels: 1.5 }, RangeError],
        [{ ...CFG, num_labels: "2" }, TypeError], [{ ...CFG, id2label: { 0: "a" } }, RangeError], [{ ...CFG, id2label: {} }, RangeError], [{ ...labelled, id2label: { 0: "a", 1: "b", 2: "c" } }, RangeError], [{ ...CFG, id2label: 2 }, TypeError],
        [{ ...CFG, position_embedding_type: "relative_key" }, RangeError], [{ ...CFG, position_embedding_type: "absolute\0x" }, RangeError], [{ ...CFG, position_embedding_type: 1 }, RangeError], [{ ...CFG, hidden_act: "gelu\0x" }, RangeError]])
        await a.rejects(CrossEncoder.create(st, cfg), kind, JSON.stringify(cfg));
    await a.rejects(CrossEncoder.create(st, { ...CFG, num_labels: 3 }).catch((e) => { a.match(e.message, /has 2 labels, the config declares 3/); throw e; }), RangeError);
    const base = await BertEncoder.create(st, CFG);
    a.eq((await base.embed([1])).length, 16, "BertEncoder reads the encoder of a classifier file");
    base.close();
    await a.rejects(BertEncoder.create(st, { ...CFG, position_embedding_type: "relative_key" }), RangeError, "BertEncoder refuses relative positions too");
    await a.rejects(BertEncoder.create(st, { ...CFG, hidden_act: "gelu\0x" }), RangeError);
    await a.rejects(BertEncoder.create(st, CFG, { weights: "f32\0x" }), RangeError);
    (await BertEncoder.create(st, { ...CFG, num_labels: 99, id2label: 7 })).close();
    for (const key of ["num_labels", "id2label", "position_embedding_type"]) {
        class Boom extends Error {}
        const cfg = { ...CFG };
        Object.defineProperty(cfg, key, { enumerable: true, get() { throw new Boom(); } });
        await a.rejects(CrossEncoder.create(st, cfg), Boom, "a throwing getter on " + key);
    }
    class Trap extends Error {}
    await a.rejects(CrossEncoder.create(st, { ...CFG, id2label: new Proxy({}, { ownKeys() { throw new Trap(); } }) }), Trap, "a throwing ownKeys trap");
    await a.rejects(CrossEncoder.create(st), TypeError);
    await a.rejects(CrossEncoder.create({}, CFG), TypeError);
    for (const bad of [undefined, null, 5, "x", () => 1]) await a.rejects(CrossEncoder.create(st, bad), TypeError);
    await a.rejects(CrossEncoder.create(st, CFG, { nope: 1 }), TypeError);
    await a.rejects(CrossEncoder.create(st, CFG, { weights: "int4" }), RangeError);
    await a.rejects(CrossEncoder.create(st, CFG, { prefix: "model." }), RangeError);
    a.throws(() => new CrossEncoder(), TypeError);
    st.close();
    await a.rejects(CrossEncoder.create(st, CFG), TypeError, "a closed file");
    const plain = await load(globalThis.__W);
    await a.rejects(CrossEncoder.create(plain, CFG), RangeError, "an encoder file has no head");
    plain.close();
});

t.test("a getter cannot close the encoder, classifier or file a call is using", async (a) => {
    await fixture();
    const st = await load(headWeights(globalThis.__W, 16, 2, 4107));
    const enc = await BertEncoder.create(st, CFG), cls = await CrossEncoder.create(st, CFG);
    await a.rejects(enc.embed([1, 2], { get threads() { enc.close(); return 1; } }), TypeError, "embed options");
    await a.rejects(enc.embed({ length: 2, get 0() { enc.close(); return 1; }, 1: 2 }), TypeError, "embed ids");
    await a.rejects(cls.score([1, 2], { get activation() { cls.close(); return "none"; } }), TypeError, "score options");
    await a.rejects(cls.score({ length: 2, get 0() { cls.close(); return 1; }, 1: 2 }), TypeError, "score ids");
    await a.rejects(CrossEncoder.create(st, { ...CFG, get num_labels() { st.close(); return 2; } }), TypeError, "create config");
    await a.rejects(BertEncoder.create(st, CFG, { get prefix() { st.close(); return ""; } }), TypeError, "create options");
    a.eq(enc.closed, false);
    a.eq(cls.closed, false);
    a.eq(st.closed, false);
    a.eq((await cls.score([1, 2])).length, 2, "still usable");
    enc.close();
    cls.close();
    st.close();
});

t.test("CrossEncoder.score: hostile inputs, one call at a time", async (a) => {
    await fixture();
    const st = await load(headWeights(globalThis.__W, 16, 2, 4105));
    const enc = await CrossEncoder.create(st, CFG), other = await BertEncoder.create(st, CFG);
    for (const bad of [undefined, null, 5, "abc", {}, () => 1, true]) await a.rejects(enc.score(bad), TypeError, String(bad));
    await a.rejects(enc.score([]), RangeError);
    await a.rejects(enc.score([[1], []]), RangeError);
    await a.rejects(enc.score(Uint32Array.of(30)), RangeError, "id == vocab");
    await a.rejects(enc.score(new Uint32Array(21)), RangeError, "21 > maxSequence 20");
    await a.rejects(enc.score([1, 2], { batch: 3 }), RangeError);
    const e = await enc.score([30]).then(() => null, (x) => x);
    a.ok(e instanceof RangeError && /^CrossEncoder\.score: .*vocabulary/.test(e.message), String(e && e.message));
    for (const o of [{ activation: "softmax" }, { activation: 1 }, { activation: "sigmoid\0" }, { activation: "none\0x" }, { pooling: "cls" }, { normalize: true }, { nope: 1 }, { threads: 0 }, { threads: 257 }, { batch: 0 }, { tokenTypeIds: [2, 2] }, { attentionMask: [1] }])
        await a.rejects(enc.score([1, 2], o), Error, JSON.stringify(o));
    await a.rejects(enc.score([1, 2], { activation: "sigmoid\0" }), RangeError);
    await a.rejects(other.embed([1, 2], { pooling: "mean\0x" }), RangeError, "embed options are exact too");
    await a.rejects(other.embed([1, 2], { activation: "none" }), TypeError, "embed has no activation");
    let called = 0;
    await a.rejects(enc.score([1], { activation: { toString() { called++; return "none"; } } }), RangeError);
    await a.rejects(enc.score({ length: 1, 0: { valueOf() { called++; return 1; } } }), TypeError);
    a.eq(called, 0, "nothing is coerced");
    class Boom extends Error {}
    await a.rejects(enc.score([1], { get activation() { throw new Boom(); } }), Boom);
    await a.rejects(enc.score([1], { get tokenTypeIds() { throw new Boom(); } }), Boom);
    await a.rejects(CrossEncoder.prototype.score.call(other, [1]), TypeError, "a BertEncoder is not a CrossEncoder");
    await a.rejects(BertEncoder.prototype.embed.call(enc, [1]), TypeError, "a CrossEncoder is not a BertEncoder");
    const labelsOf = Object.getOwnPropertyDescriptor(CrossEncoder.prototype, "labels").get;
    a.throws(() => labelsOf.call(other), TypeError);
    const ids = Array.from({ length: 64 }, (_, i) => Array.from({ length: 20 }, (_, j) => (i + j) % 30));
    const p1 = enc.score(ids);
    await a.rejects(enc.score([1]), TypeError, "a second call while one is in flight");
    a.throws(() => enc.close(), TypeError, "close while a call runs");
    a.eq((await p1).length, 128);
    a.eq((await enc.score([1, 2])).length, 2, "usable again");
    let dropped = await CrossEncoder.create(st, CFG);
    const p2 = dropped.score(ids);
    dropped = null;
    gc();
    a.eq((await p2).length, 128, "a classifier dropped while its call runs lives until the call ends");
    enc.close();
    other.close();
    st.close();
});

async function rerank(modelDir, query, passages) {
    const cfg = JSON.parse(file.readFile(modelDir + "/config.json"));
    const tok = Tokenizer.fromJSON(modelDir + "/tokenizer.json");
    const st = await loadSafetensors(modelDir + "/model.safetensors");
    const enc = await CrossEncoder.create(st, cfg);
    try {
        const b = tok.encodeBatchFull(passages.map((p) => [query, p]), { maxLength: enc.maxSequence, padding: "longest" });
        const scores = await enc.score(b.ids, { batch: b.rows, attentionMask: b.attentionMask, tokenTypeIds: b.typeIds });
        return { scores, batch: b, tok };
    } finally {
        enc.close();
        st.close();
    }
}

function tinyTokenizer() {
    const words = ["[PAD]", "[UNK]", "[CLS]", "[SEP]", "how", "many", "people", "live", "in", "berlin", "museum", "##s", "the", "city", "of", "?", ".", "known"];
    const vocab = Object.fromEntries(words.map((w, i) => [w, i]));
    const special = (s, type) => ({ SpecialToken: { id: s, type_id: type } });
    const seqOf = (s, type) => ({ Sequence: { id: s, type_id: type } });
    return JSON.stringify({
        truncation: null, padding: null, added_tokens: [],
        normalizer: { type: "BertNormalizer", clean_text: true, handle_chinese_chars: true, strip_accents: null, lowercase: true },
        pre_tokenizer: { type: "BertPreTokenizer" },
        post_processor: {
            type: "TemplateProcessing",
            single: [special("[CLS]", 0), seqOf("A", 0), special("[SEP]", 0)],
            pair: [special("[CLS]", 0), seqOf("A", 0), special("[SEP]", 0), seqOf("B", 1), special("[SEP]", 1)],
            special_tokens: { "[CLS]": { id: "[CLS]", ids: [2], tokens: ["[CLS]"] }, "[SEP]": { id: "[SEP]", ids: [3], tokens: ["[SEP]"] } },
        },
        model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 100, vocab },
    });
}

t.test("a classifier head large enough to matter leaves the JS thread", async (a) => {
    await fixture();
    const st = await load(headWeights(globalThis.__W, 16, 4096, 4108));
    const enc = await CrossEncoder.create(st, CFG);
    const p = enc.score(Array.from({ length: 64 }, () => [1]));
    a.throws(() => enc.close(), TypeError, "64 one-token pairs are 0.5 MFLOP of encoder and 8 MFLOP of head: the call is still in flight");
    a.eq((await p).length, 64 * 4096);
    enc.close();
    st.close();
});

t.test("query/passage pairs: dyna:nlp encodeBatchFull into CrossEncoder.score", async (a) => {
    await fixture();
    const model = String(dir) + "/rerank";
    file.makeDir(model);
    const W = headWeights(globalThis.__W, 16, 1, 4106);
    file.writeFile(model + "/model.safetensors", safetensorsBytes(hfNames(W), { format: "pt" }));
    file.writeFile(model + "/config.json", JSON.stringify({ ...CFG, id2label: { 0: "LABEL_0" } }));
    file.writeFile(model + "/tokenizer.json", tinyTokenizer());
    const passages = ["Berlin.", "the city of museums known in the city of Berlin.", "museums"];
    const { scores, batch, tok } = await rerank(model, "How many people live in Berlin?", passages);
    a.eq(batch.rows, 3);
    a.ok(batch.length > batch.lengths[0], "rows are padded");
    a.eq(batch.length, 20, "the long passage is truncated to maxSequence");
    for (let i = 0; i < 3; i++) {
        const n = batch.lengths[i], at = i * batch.length;
        const ids = Array.from(batch.ids.subarray(at, at + n)), types = Array.from(batch.typeIds.subarray(at, at + n));
        a.ok(types.includes(1) && types[0] === 0, "segment ids of row " + i);
        close(a, scores.subarray(i, i + 1), refScore(W, CFG, ids, null, types, false), 5e-5, "row " + i + " equals the unpadded reference");
    }
    a.ne(scores[0], scores[2]);
    tok.close();
});

t.test("published: ms-marco-MiniLM-L6-v2 scores of its model card (needs the model files)", async (a) => {
    const modelDir = (getEnv("DYNA_UGC") || ".agent-work/ugc") + "/ms-marco-MiniLM-L6-v2";
    const missing = ["config.json", "tokenizer.json", "model.safetensors"].filter((n) => !file.exists(modelDir + "/" + n));
    if (missing.length) a.skip("ms-marco-MiniLM-L6-v2: " + missing.join(", ") + " missing under " + modelDir);
    const { scores, tok } = await rerank(modelDir, "How many people live in Berlin?",
        ["Berlin had a population of 3,520,031 registered inhabitants in an area of 891.82 square kilometers.", "Berlin is well known for its museums."]);
    close(a, scores, [8.607138, -4.320078], 1e-3, "https://huggingface.co/cross-encoder/ms-marco-MiniLM-L6-v2");
    tok.close();
});

await t.run();
