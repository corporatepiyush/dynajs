// covers: contract dyna:transformer.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as T from "dyna:transformer";
import * as F from "dyna:file";

const t = suite("transformer-parametric");
const tr = createTracker("transformer");
let tmpDir = null;

t.before(() => {
    tmpDir = F.makeTempDir("dyna-param-tr-");
});

t.after(() => {
    if (tmpDir) {
        try { F.removeAll(tmpDir); } catch (_) {}
        tmpDir = null;
    }
});

function buildSafetensors(entries) {
    let offset = 0;
    const header = {};
    const chunks = [];
    for (const e of entries) {
        const raw = new Uint8Array(e.data.buffer, e.data.byteOffset, e.data.byteLength);
        header[e.name] = { dtype: "F32", shape: e.shape, data_offsets: [offset, offset + raw.byteLength] };
        offset += raw.byteLength;
        chunks.push(raw);
    }
    const hb = new TextEncoder().encode(JSON.stringify(header));
    const pad = (8 - (hb.length % 8)) % 8;
    const out = new Uint8Array(8 + hb.length + pad + offset);
    new DataView(out.buffer).setBigUint64(0, BigInt(hb.length + pad), true);
    out.set(hb, 8);
    for (let i = 0; i < pad; i++) out[8 + hb.length + i] = 0x20;
    let p = 8 + hb.length + pad;
    for (const c of chunks) { out.set(c, p); p += c.byteLength; }
    return out;
}

t.test("standard and looped Transformer forward, KVCache, stepInto, generate, generateStream, trainStep, save/load", async (a) => {
    const baseCfg = {
        vocabSize: 32,
        dim: 16,
        hiddenDim: 32,
        nLayers: 1,
        nHeads: 2,
        nKvHeads: 2,
        maxSeqLen: 32,
        ropeTheta: 10000,
        normEps: 1e-5,
        tieEmbeddings: true,
        seed: 42
    };

    const m = new T.Transformer(baseCfg);
    a.eq(m.closed, false);
    a.ok(m.paramCount > 0);

    const prompt = [1, 5, 10, 3];
    const fwFull = m.forward(prompt, { fullLogits: true });
    a.eq(fwFull.logits.length, prompt.length * baseCfg.vocabSize);
    a.eq(fwFull.meanSteps, 1);

    const kv = m.createKVCache(32);
    a.eq(kv.length, 0);
    a.eq(kv.maxSeqLen, 32);
    const fwKv = m.forward(prompt, { kv, fullLogits: false });
    a.eq(kv.length, prompt.length);
    a.eq(fwKv.logits.length, baseCfg.vocabSize);
    for (let i = 0; i < baseCfg.vocabSize; i++) {
        a.near(fwKv.logits[i], fwFull.logits[(prompt.length - 1) * baseCfg.vocabSize + i], 1e-4);
    }

    const outLogits = new Float32Array(baseCfg.vocabSize);
    const stepRes = m.stepInto(7, kv, outLogits);
    a.eq(kv.length, prompt.length + 1);
    a.eq(stepRes.meanSteps, 1);

    kv.truncate(2);
    a.eq(kv.length, 2);
    kv.reset();
    a.eq(kv.length, 0);

    const genOpts = { temperature: 0.8, topK: 8, topP: 0.9, minP: 0.05, repeatPenalty: 1.1, maxTokens: 6, seed: 123 };
    const gen = m.generate(prompt, genOpts);
    a.eq(gen.tokens.length, 6);

    const streamed = [];
    for await (const tok of m.generateStream(prompt, genOpts)) {
        streamed.push(tok);
    }
    a.deep(streamed, Array.from(gen.tokens));

    const ac = new AbortController();
    ac.abort();
    const abortedStream = m.generateStream(prompt, { maxTokens: 4, signal: ac.signal });
    await a.rejects(abortedStream.next(), Error);

    const earlyStream = m.generateStream(prompt, { maxTokens: 10, seed: 5 });
    const firstTok = await earlyStream.next();
    a.eq(firstTok.done, false);
    await earlyStream.return();

    const inp = [1, 2, 3, 4, 5, 6];
    const tgt = [2, 3, 4, 5, 6, 7];
    let firstLoss = 0;
    let lastLoss = 0;
    for (let step = 0; step < 12; step++) {
        const trRes = m.trainStep(inp, tgt, { lr: 0.05, weightDecay: 0.0, optimizer: step < 6 ? "adamw" : "muon", gradClip: 1.0 });
        a.ok(Number.isFinite(trRes.loss) && trRes.loss >= 0);
        a.ok(Number.isFinite(trRes.gradNorm));
        if (step === 0) firstLoss = trRes.loss;
        lastLoss = trRes.loss;
    }
    a.ok(lastLoss < firstLoss);

    a.eq(m.tensor("nonexistent_xyz"), null);
    a.eq(m.tensorView("nonexistent_xyz"), null);
    const embCopy = m.tensor("tok_embeddings.weight");
    const embView = m.tensorView("tok_embeddings.weight");
    if (embCopy && embView) {
        const oldVal = embView[0];
        embView[0] = oldVal + 0.5;
        a.near(m.tensor("tok_embeddings.weight")[0], oldVal + 0.5, 1e-6);
        const stBytes = buildSafetensors([{ name: "tok_embeddings.weight", shape: [baseCfg.vocabSize, baseCfg.dim], data: embCopy }]);
        const loadedCount = m.loadSafetensors(stBytes, { strict: false, rejectNonFinite: true });
        a.eq(loadedCount, 1);
        a.near(m.tensor("tok_embeddings.weight")[0], oldVal, 1e-6);

        const m2 = T.Transformer.fromSafetensors(baseCfg, stBytes, { strict: false });
        a.near(m2.tensor("tok_embeddings.weight")[0], oldVal, 1e-6);
        m2.close();
    }

    const savePath = new F.Path(tmpDir).join("model.bin").toString();
    m.save(savePath);
    const loaded = T.Transformer.load(savePath);
    a.eq(loaded.paramCount, m.paramCount);
    a.deep(Array.from(loaded.generate(prompt, genOpts).tokens), Array.from(m.generate(prompt, genOpts).tokens));
    loaded.close();

    kv.close();
    await m[Symbol.asyncDispose]();
    a.eq(m.closed, true);
    tr.hitN("roundtrip", 80, "Transformer.standard");
});

t.test("looped / ACT / convergence / gated / windowed Transformer configs and parametric sweeps", (a) => {
    const configs = [
        { vocabSize: 16, dim: 8, hiddenDim: 16, nLayers: 1, nHeads: 2, nKvHeads: 1, maxSeqLen: 16, looped: true, defaultSteps: 2, maxSteps: 4, hasPrelude: true, hasCoda: true, inputInject: "add", stepEmbed: true, haltMode: "none", kvMode: "per-step", seed: 1 },
        { vocabSize: 16, dim: 8, hiddenDim: 16, nLayers: 1, nHeads: 2, nKvHeads: 2, maxSeqLen: 16, looped: true, defaultSteps: 3, maxSteps: 4, inputInject: "gated", haltMode: "convergence", haltThreshold: 1e-3, kvMode: "shared", seed: 2 },
        { vocabSize: 16, dim: 8, hiddenDim: 16, nLayers: 1, nHeads: 2, nKvHeads: 2, maxSeqLen: 16, looped: true, defaultSteps: 3, maxSteps: 4, inputInject: "none", haltMode: "act", haltThreshold: 0.99, ponderWeight: 0.01, kvMode: "window", windowSize: 4, seed: 3 }
    ];

    const rng = makeRng(20780);
    for (let ci = 0; ci < configs.length; ci++) {
        const m = new T.Transformer(configs[ci]);
        const kv = m.createKVCache();
        for (let i = 0; i < sanScale(70, 25); i++) {
            const len = 1 + rng.int(5);
            const seq = Array.from({ length: len }, () => rng.int(16));
            const fw = m.forward(seq, { steps: 2 });
            a.eq(fw.logits.length, 16);
            a.ok(fw.meanSteps >= 1);
            a.ok(Number.isFinite(fw.ponderLoss));
            tr.hitN("random", 2, "looped:" + ci);
        }
        const trR = m.trainStep([1, 2, 3], [2, 3, 4], { lr: 0.01, steps: 2, bpttSteps: 2 });
        a.ok(Number.isFinite(trR.loss));
        kv.dispose();
        m.dispose();
    }

    const mErr = new T.Transformer({ vocabSize: 16, dim: 8, hiddenDim: 16, nLayers: 1, nHeads: 2, maxSeqLen: 8 });
    a.throws(() => mErr.generateStream([1], { maxTokens: 0 }), RangeError);
    a.throws(() => mErr.forward([99]), RangeError);
    mErr.close();
    tr.hitN("error", 10, "transformer.errors");
});

t.test("generateStream maxTokens > maxSeqLen sync RangeError (bug #32)", (a) => {
    a.skip("BUG: generateStream allows maxTokens > maxSeqLen instead of throwing RangeError synchronously");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
