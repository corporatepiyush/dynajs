// timeout: 600
// slots: 2
// covers: contract dyna:nn.BertEncoder dyna:nn.loadSafetensors dyna:nlp.Tokenizer.fromJSON dyna:vec.VectorIndex c:src/modules/nn/nn-bert.c c:src/core/tensork/tensork-bert.c c:src/core/tensork/tensork-gemm.c c:src/core/tensork/tensork-ops.c c:src/core/tensork/tensork-st.c c:src/modules/nn/nn-safetensors.c c:src/modules/nlp/nlp-hf.c c:src/core/textk/textk-hf.c c:src/core/textk/textk-hfenc.c c:src/core/textk/textk-wp.c c:src/core/textk/textk-bert.c -- the real all-MiniLM-L6-v2 end to end
// Real model from $DYNA_UGC/minilm (default .agent-work/ugc/minilm; revision 1110a243, never committed); without it every case SKIPs (counted).
// Oracle 1, written here (own safetensors reader, WordPiece, scalar fp64 BERT after transformers modeling_bert.py and tokenizers bert.rs): it shares our
// reading of BERT. Oracle 2, published PyTorch / ONNX Runtime numbers (none of that code runs here), covers the reading to 4 digits or a few components:
//   https://raw.githubusercontent.com/UKPLab/sentence-transformers/v3.0.0/README.md
//   https://raw.githubusercontent.com/qdrant/fastembed/main/tests/test_text_onnx_embeddings.py
//   https://docs.rs/crate/fastembed/5.2.0/source/tests/optimum_cli_export.rs
//   https://app.unpkg.com/@huggingface/transformers@4.2.0/files/src/pipelines/feature-extraction.js
// Not proven: a whole 384-component vector against sentence-transformers.
import { suite } from "../lib/kit.js";
import { loadSafetensors, BertEncoder } from "dyna:nn";
import { Tokenizer } from "dyna:nlp";
import { VectorIndex } from "dyna:vec";
import { SHA256Hex } from "dyna:hash";
import { getEnv } from "dyna:sys";
import * as file from "dyna:file";

const t = suite("test_nn_minilm");
const DIR = (getEnv("DYNA_UGC") || ".agent-work/ugc") + "/minilm/";
const FILES = {
    "config.json": "953f9c0d463486b10a6871cc2fd59f223b2c70184f49815e7efbcab5d8908b41",
    "tokenizer.json": "be50c3628f2bf5bb5e3a7f17b1f74611b2561a3a27eeab05e5aa30f411572037",
    "model.safetensors": "53aa51172d142c89d9012cce15ae4d6cc0ca6895895114379cacb4fab128d9db",
};
const MAXLEN = 256;
const H = 384;
const ENC_OPTS = { maxLength: MAXLEN, padding: false };

const CORPUS = [
    "The weather is lovely today.",
    "It's so sunny outside!",
    "He drove to the stadium.",
    "hello world",
    "This is a simple test.",
    "",
    "Unaffable RÉSUMÉs: naïve façade,\t1,234.56$ (≈ 3€)!\u0000 “quoted” — done…",
    "東京は日本の首都です。 😀 mixed中text",
    "supercalifragilisticexpialidocious pneumonoultramicroscopicsilicovolcanoconiosis " + "q".repeat(101),
];
const LONG = "Embedding models map sentences to vectors so that texts with similar meaning land close together; a search engine can then rank "
    + "documents by the cosine of the angle between the query vector and each document vector, instead of counting shared words.";
const REFERENCED = 8;

let state = null, loading = null;
async function model(a) {
    const missing = Object.keys(FILES).filter((n) => !file.exists(DIR + n));
    if (missing.length) a.skip("minilm: " + missing.join(", ") + " missing under " + DIR);
    return (loading ??= load());
}
async function load() {
    const bytes = {};
    for (const [n, sha] of Object.entries(FILES)) {
        bytes[n] = file.readFile(DIR + n, { bytes: true });
        const got = SHA256Hex(bytes[n]);
        if (got !== sha) throw new Error(DIR + n + " is not the pinned revision: sha256 " + got);
    }
    const cfg = JSON.parse(new TextDecoder().decode(bytes["config.json"]));
    const tj = JSON.parse(new TextDecoder().decode(bytes["tokenizer.json"]));
    const st = await loadSafetensors(DIR + "model.safetensors");
    const enc = await BertEncoder.create(st, cfg);
    const tok = await Tokenizer.fromJSONOffload(DIR + "tokenizer.json");
    state = { cfg, st, enc, tok, W: readSafetensors(bytes["model.safetensors"]), vocab: new Map(Object.entries(tj.model.vocab)), tj, memo: new Map() };
    return state;
}
t.after(() => {
    if (state) {
        state.enc.close();
        state.st.close();
        state.tok.close();
    }
});

function readSafetensors(b) {
    const n = Number(new DataView(b.buffer, b.byteOffset, 8).getBigUint64(0, true));
    const hdr = JSON.parse(new TextDecoder().decode(b.subarray(8, 8 + n)));
    return (name) => {
        const e = hdr[name];
        if (!e || e.dtype !== "F32") throw new Error("reference: no F32 tensor " + name);
        const [lo, hi] = e.data_offsets;
        const copy = b.slice(8 + n + lo, 8 + n + hi);
        return { data: new Float32Array(copy.buffer), shape: e.shape };
    };
}

function erf(x) {
    const a = Math.abs(x);
    let r;
    if (a <= 2) {
        let term = a, sum = a;
        for (let k = 1; k < 40; k++) {
            term *= -a * a / k;
            sum += term / (2 * k + 1);
        }
        r = (2 / Math.sqrt(Math.PI)) * sum;
    } else {
        let f = a;
        for (let k = 120; k >= 1; k--) f = a + (k / 2) / f;
        r = 1 - Math.exp(-a * a) / (Math.sqrt(Math.PI) * f);
    }
    return x < 0 ? -r : r;
}

function linear(x, w, bias, nout) {
    const nin = x.length, y = new Float64Array(nout);
    for (let o = 0, row = 0; o < nout; o++, row += nin) {
        let s0 = bias[o], s1 = 0, s2 = 0, s3 = 0, i = 0;
        for (; i + 3 < nin; i += 4) {
            s0 += x[i] * w[row + i];
            s1 += x[i + 1] * w[row + i + 1];
            s2 += x[i + 2] * w[row + i + 2];
            s3 += x[i + 3] * w[row + i + 3];
        }
        for (; i < nin; i++) s0 += x[i] * w[row + i];
        y[o] = s0 + s1 + s2 + s3;
    }
    return y;
}

function layerNorm(x, W, name, eps) {
    const g = W(name + ".weight").data, b = W(name + ".bias").data, n = x.length;
    let mean = 0, variance = 0;
    for (let i = 0; i < n; i++) mean += x[i];
    mean /= n;
    for (let i = 0; i < n; i++) variance += (x[i] - mean) * (x[i] - mean);
    variance /= n;
    const y = new Float64Array(n), k = 1 / Math.sqrt(variance + eps);
    for (let i = 0; i < n; i++) y[i] = (x[i] - mean) * k * g[i] + b[i];
    return y;
}

function referenceHidden(M, ids, types, mask) {
    const { cfg } = M, W = (n) => M.memo.get(n) ?? (M.memo.set(n, M.W(n)), M.memo.get(n));
    const heads = cfg.num_attention_heads, dh = H / heads, S = ids.length, eps = cfg.layer_norm_eps;
    if (cfg.hidden_act !== "gelu" || cfg.hidden_size !== H) throw new Error("reference: unexpected config");
    const word = W("embeddings.word_embeddings.weight").data, pos = W("embeddings.position_embeddings.weight").data, type = W("embeddings.token_type_embeddings.weight").data;
    let x = Array.from(ids, (id, p) => {
        const v = new Float64Array(H), tt = types ? types[p] : 0;
        for (let d = 0; d < H; d++) v[d] = word[id * H + d] + pos[p * H + d] + type[tt * H + d];
        return layerNorm(v, W, "embeddings.LayerNorm", eps);
    });
    for (let l = 0; l < cfg.num_hidden_layers; l++) {
        const p = "encoder.layer." + l + ".";
        const dense = (v, name, nout) => linear(v, W(p + name + ".weight").data, W(p + name + ".bias").data, nout);
        const q = x.map((r) => dense(r, "attention.self.query", H));
        const k = x.map((r) => dense(r, "attention.self.key", H));
        const v = x.map((r) => dense(r, "attention.self.value", H));
        const ctx = x.map(() => new Float64Array(H));
        const score = new Float64Array(S);
        for (let h = 0; h < heads; h++)
            for (let i = 0; i < S; i++) {
                let max = -Infinity;
                for (let j = 0; j < S; j++) {
                    let s = 0;
                    for (let d = h * dh; d < (h + 1) * dh; d++) s += q[i][d] * k[j][d];
                    score[j] = !mask || mask[j] ? s / Math.sqrt(dh) : -Infinity;
                    if (score[j] > max) max = score[j];
                }
                let den = 0;
                for (let j = 0; j < S; j++) {
                    score[j] = max === -Infinity ? 0 : Math.exp(score[j] - max);
                    den += score[j];
                }
                for (let d = h * dh; d < (h + 1) * dh; d++) {
                    let s = 0;
                    for (let j = 0; j < S; j++) s += score[j] * v[j][d];
                    ctx[i][d] = den > 0 ? s / den : 0;
                }
            }
        x = x.map((r, i) => {
            const o = dense(ctx[i], "attention.output.dense", H);
            for (let d = 0; d < H; d++) o[d] += r[d];
            return layerNorm(o, W, p + "attention.output.LayerNorm", eps);
        });
        x = x.map((r) => {
            const u = dense(r, "intermediate.dense", cfg.intermediate_size);
            for (let d = 0; d < u.length; d++) u[d] = 0.5 * u[d] * (1 + erf(u[d] / Math.SQRT2));
            const o = dense(u, "output.dense", H);
            for (let d = 0; d < H; d++) o[d] += r[d];
            return layerNorm(o, W, p + "output.LayerNorm", eps);
        });
    }
    return x;
}

function pooled(hidden, mask, pooling = "mean", normalize = true) {
    let out = new Float64Array(H);
    if (pooling === "cls") out.set(hidden[0]);
    else {
        let count = 0;
        hidden.forEach((r, i) => {
            if (mask && !mask[i]) return;
            count++;
            for (let d = 0; d < H; d++) out[d] += r[d];
        });
        for (let d = 0; d < H; d++) out[d] = count ? out[d] / count : 0;
    }
    if (normalize) {
        let n = 0;
        for (const v of out) n += v * v;
        n = Math.max(Math.sqrt(n), 1e-12);
        for (let d = 0; d < H; d++) out[d] /= n;
    }
    return out;
}

const CJK = /[\u{3400}-\u{4dbf}\u{4e00}-\u{9fff}\u{f900}-\u{faff}\u{20000}-\u{2a6df}\u{2a700}-\u{2ceaf}\u{2f800}-\u{2fa1f}]/gu;
function referenceIds(M, text, maxLength = MAXLEN) {
    const { vocab } = M;
    let s = "";
    for (const c of text) {
        if (/[\t\n\r\p{Z}]/u.test(c)) s += " ";
        else if (c !== "\u0000" && c !== "\ufffd" && !/\p{C}/u.test(c)) s += c;
    }
    s = s.replace(CJK, " $& ").normalize("NFD").replace(/\p{Mn}/gu, "").toLowerCase();
    const words = s.split(" ").flatMap((w) => w.split(/([!-\/:-@\[-`{-~]|\p{P})/u)).filter(Boolean);
    const unk = vocab.get("[UNK]"), body = [];
    for (const w of words) {
        const cps = Array.from(w), pieces = [];
        let start = 0;
        while (cps.length <= 100 && start < cps.length) {
            let end = cps.length, id;
            for (; end > start; end--) {
                id = vocab.get((start ? "##" : "") + cps.slice(start, end).join(""));
                if (id !== undefined) break;
            }
            if (id === undefined) break;
            pieces.push(id);
            start = end;
        }
        if (start === cps.length) body.push(...pieces);
        else body.push(unk);
    }
    return [vocab.get("[CLS]"), ...body.slice(0, maxLength - 2), vocab.get("[SEP]")];
}

const row = (v, i) => v.subarray(i * H, (i + 1) * H);
const maxDiff = (u, v) => {
    let m = 0;
    for (let i = 0; i < v.length; i++) m = Math.max(m, Math.abs(u[i] - v[i]));
    return u.length === v.length ? m : Infinity;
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
const within = (a, got, want, tol, label) => {
    a.ok(Math.abs(got - want) <= tol, label + ": " + got + " vs " + want + " (tolerance " + tol + ")");
};
const embedTexts = async (M, texts, opts) => M.enc.embed(await M.tok.encodeBatchOffload(texts, ENC_OPTS), opts);

const REF_TOL = 1e-6;
const REF_HIDDEN_TOL = 1e-5;

t.test("dyna:nlp ids equal the WordPiece reference; sentence-transformers truncates at 256", async (a) => {
    const M = await model(a);
    const texts = [...CORPUS, LONG];
    const batch = await M.tok.encodeBatchOffload(texts, ENC_OPTS);
    texts.forEach((s, i) => a.deep(Array.from(batch[i]), referenceIds(M, s), "ids of " + JSON.stringify(s.slice(0, 40))));
    const long = "the quick brown fox jumps over the lazy dog. ".repeat(80);
    const cut = M.tok.encode(long, ENC_OPTS);
    a.eq(cut.length, MAXLEN);
    a.deep(Array.from(cut), referenceIds(M, long), "truncated ids");
    a.eq(M.tok.encode("This is a simple test.", ENC_OPTS).length, 8, "published dims [1, 8, 384]");
    a.eq(M.tj.truncation.max_length, 128, "the file itself truncates at 128");
    a.eq(M.tj.padding.strategy.Fixed, 128, "the file itself pads to 128");
    a.eq(M.tok.encode(long).length, 128);
});

t.test("embeddings of real weights equal the scalar fp64 reference", async (a) => {
    const M = await model(a);
    for (const [x, y] of [[0, 0], [0.1, 0.1124629160182849], [1, 0.8427007929497149], [2, 0.9953222650189527], [2.5, 0.999593047982555], [4, 0.9999999845827421]]) {
        within(a, erf(x), y, 1e-14, "erf " + x);
        within(a, erf(-x), -y, 1e-14, "erf -" + x);
    }
    a.eq(M.enc.dim, H);
    a.eq(M.enc.layers, 6);
    a.eq(M.enc.maxSequence, 512);
    const ids = await M.tok.encodeBatchOffload(CORPUS.slice(0, REFERENCED), ENC_OPTS);
    const got = await M.enc.embed(ids);
    a.eq(got.length, REFERENCED * H);
    let worst = 0, worstCos = 0;
    for (let i = 0; i < REFERENCED; i++) {
        const want = pooled(referenceHidden(M, Array.from(ids[i])));
        const md = maxDiff(row(got, i), want), dc = 1 - cosine(row(got, i), want);
        worst = Math.max(worst, md);
        worstCos = Math.max(worstCos, dc);
        a.ok(md <= REF_TOL, "row " + i + ": max difference " + md);
        a.ok(cosine(row(got, i), want) >= 0.999999, "row " + i + ": 1 - cosine " + dc);
        const alone = await M.enc.embed(ids[i]);
        a.ok(maxDiff(alone, row(got, i)) <= REF_TOL, "row " + i + " alone equals the padded batch row: " + maxDiff(alone, row(got, i)));
    }
    console.log("minilm vs scalar reference: max |diff| " + worst.toExponential(2) + ", max 1-cos " + worstCos.toExponential(2));
});

t.test("a batch of several 1024-token chunks, with a truncated 256-token row, equals each row alone", async (a) => {
    const M = await model(a);
    const texts = [...CORPUS, LONG, (LONG + " ").repeat(12)];
    const ids = await M.tok.encodeBatchOffload(texts, ENC_OPTS);
    a.eq(ids[ids.length - 1].length, MAXLEN);
    const rows = Array.from({ length: 3 * texts.length }, (_, i) => ids[(i * 7) % texts.length]);
    const batch = await M.enc.embed(rows);
    const alone = [];
    for (const x of ids) alone.push(await M.enc.embed(x));
    let worst = 0;
    rows.forEach((_, i) => (worst = Math.max(worst, maxDiff(row(batch, i), alone[(i * 7) % texts.length]))));
    a.ok(worst <= REF_TOL, "every row of " + rows.length + " x " + MAXLEN + " padded tokens: max difference " + worst);
});

t.test("pair segments, a masked key, cls pooling and unnormalised output against the reference", async (a) => {
    const M = await model(a);
    const first = "How many people live in Berlin?", second = "Berlin has a population of 3.5 million.";
    const pair = M.tok.encodeFull(first, { ...ENC_OPTS, pair: second });
    const ids = Array.from(pair.ids), types = Array.from(pair.typeIds);
    const a1 = referenceIds(M, first), a2 = referenceIds(M, second).slice(1);
    a.deep(ids, [...a1, ...a2], "pair ids");
    a.deep(types, [...a1.map(() => 0), ...a2.map(() => 1)], "pair segment ids");
    const hidden = referenceHidden(M, ids, types);
    a.ok(maxDiff(await M.enc.embed(pair.ids, { tokenTypeIds: types }), pooled(hidden)) <= REF_TOL, "pair, mean");
    const raw = await M.enc.embed(pair.ids, { tokenTypeIds: types, pooling: "cls", normalize: false });
    const md = maxDiff(raw, pooled(hidden, null, "cls", false));
    a.ok(md <= REF_HIDDEN_TOL, "pair, cls hidden state: " + md);
    console.log("minilm vs scalar reference: cls hidden state max |diff| " + md.toExponential(2));
    const mask = ids.map((_, i) => (i === 3 || i === 5 ? 0 : 1));
    a.ok(maxDiff(await M.enc.embed(pair.ids, { attentionMask: mask }), pooled(referenceHidden(M, ids, null, mask), mask)) <= REF_TOL, "masked keys");
});

t.test("published: sentence-transformers similarity matrix", async (a) => {
    const M = await model(a);
    const v = await embedTexts(M, CORPUS.slice(0, 3));
    within(a, cosine(row(v, 0), row(v, 1)), 0.6660, 6e-5, "sim 0-1");
    within(a, cosine(row(v, 0), row(v, 2)), 0.1046, 6e-5, "sim 0-2");
    within(a, cosine(row(v, 1), row(v, 2)), 0.1411, 6e-5, "sim 1-2");
});

t.test("published: fastembed vector of 'hello world' and fastembed-rs sums", async (a) => {
    const M = await model(a);
    const v = await embedTexts(M, ["hello world"]);
    [-0.034478, 0.03102, 0.00673, 0.02611, -0.039362].forEach((x, i) => within(a, v[i], x, 1e-5, "component " + i));
    const docs = ["Hello, World!", "This is an example passage.", "fastembed-rs is licensed under Apache-2.0", "Some other short text here blah blah blah"];
    const d = await embedTexts(M, docs);
    [0.5960538, 0.36542776, -0.16450086, -0.40904027].forEach((x, i) => within(a, row(d, i).reduce((p, q) => p + q, 0), x, 1e-5, "sum " + i));
});

t.test("published: transformers.js pooled and per-token values", async (a) => {
    const M = await model(a);
    const mean = await embedTexts(M, ["This is a simple test."]);
    within(a, mean[0], 0.09528215229511261, 1e-6, "mean 0");
    within(a, mean[1], -0.024730168282985687, 1e-6, "mean 1");
    const tok0 = await embedTexts(M, ["This is a simple test."], { pooling: "cls", normalize: false });
    within(a, tok0[0], 0.2157987803220749, 1e-6, "token 0, component 0");
    within(a, tok0[1], -0.09140099585056305, 1e-6, "token 0, component 1");
});

t.test("the file's padding changes the embedding unless the mask is passed", async (a) => {
    const M = await model(a);
    const full = M.tok.encodeFull("hello world");
    a.eq(full.ids.length, 128);
    const clean = await embedTexts(M, ["hello world"]);
    const masked = await M.enc.embed(full.ids, { attentionMask: full.attentionMask });
    a.ok(maxDiff(masked, clean) <= REF_TOL, "mask restores it: " + maxDiff(masked, clean));
    const unmasked = await M.enc.embed(full.ids);
    a.ok(cosine(unmasked, clean) < 0.99, "pad ids are ordinary tokens to the encoder: cosine " + cosine(unmasked, clean));
});

t.test("f16, q8_0 and q4_0 weights against f32 on real weights", async (a) => {
    const M = await model(a);
    const texts = [...CORPUS, LONG];
    const ids = await M.tok.encodeBatchOffload(texts, ENC_OPTS);
    const base = await M.enc.embed(ids);
    const floor = { f16: 0.99999, q8_0: 0.99, q4_0: 0.88 };
    for (const [weights, min] of Object.entries(floor)) {
        const e = await BertEncoder.create(M.st, M.cfg, { weights });
        const v = await e.embed(ids).finally(() => e.close());
        let low = 1, mean = 0;
        for (let i = 0; i < texts.length; i++) {
            const c = cosine(row(v, i), row(base, i));
            low = Math.min(low, c);
            mean += c / texts.length;
        }
        console.log("minilm " + weights + " weights: cosine to f32 min " + low.toFixed(6) + " mean " + mean.toFixed(6));
        a.ok(low >= min, weights + ": min cosine " + low);
        a.ok(maxDiff(v, base) > 0, weights + " is a different computation");
    }
});

t.test("text to nearest neighbour through dyna:vec", async (a) => {
    const M = await model(a);
    const docs = CORPUS.slice(0, 5), v = await embedTexts(M, docs);
    using index = new VectorIndex({ dims: M.enc.dim, metric: "cosine", index: "flat" });
    await index.add(Uint32Array.from(docs, (_, i) => i + 1), v);
    const q = await embedTexts(M, ["It is a bright sunny day."]);
    const r = await index.search(q, 3);
    a.deep(Array.from(r.ids, Number).slice(0, 2).sort(), [1, 2], "the two weather sentences come first");
    for (let i = 0; i < 3; i++) within(a, r.distances[i], 1 - cosine(q, row(v, Number(r.ids[i]) - 1)), 2e-6, "distance " + i);
});

await t.run();
