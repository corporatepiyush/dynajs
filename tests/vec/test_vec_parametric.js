// covers: contract dyna:vec.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as V from "dyna:vec";
import * as F from "dyna:file";
import * as DS from "dyna:mmapds";

const t = suite("vec-parametric");
const tr = createTracker("vec");
let tmpDir = null;

t.before(() => {
    tmpDir = F.makeTempDir("dyna-param-vec-");
});

t.after(() => {
    if (tmpDir) {
        try { F.removeAll(tmpDir); } catch (_) {}
        tmpDir = null;
    }
});

function genVectors(rng, n, dims) {
    const out = new Float32Array(n * dims);
    for (let i = 0; i < n; i++) {
        let norm2 = 0;
        for (let j = 0; j < dims; j++) {
            const v = rng.float() * 2 - 1;
            out[i * dims + j] = v;
            norm2 += v * v;
        }
        if (norm2 < 1e-6) out[i * dims] = 1;
    }
    return out;
}

t.test("VectorIndex flat, hnsw, sq8, binary, cosine/l2/ip, filters, tombstones, save/load", async (a) => {
    const rng = makeRng(9001);
    const dims = 16;
    const n = 48;
    const vecs = genVectors(rng, n, dims);
    const ids = new BigUint64Array(n);
    for (let i = 0; i < n; i++) ids[i] = BigInt(i + 1);

    const configs = [
        { dims, metric: "l2", index: "flat", quantization: "f32" },
        { dims, metric: "cosine", index: "flat", quantization: "f32" },
        { dims, metric: "ip", index: "flat", quantization: "f32" },
        { dims, metric: "l2", index: "flat", quantization: "sq8", dyna: { rerank: true, rerankFactor: 4 } },
        { dims, metric: "cosine", index: "flat", quantization: "sq8", dyna: { rerank: false } },
        { dims, metric: "ip", index: "flat", quantization: "binary", dyna: { rerank: true, rerankFactor: 8 } },
        { dims, metric: "l2", index: "flat", quantization: "binary", dyna: { rerank: false } },
        { dims, metric: "l2", index: "hnsw", quantization: "f32", m: 8, efConstruction: 64, dyna: { efSearch: 32, seed: 42, heuristic: true, exactFallback: true } },
        { dims, metric: "cosine", index: "hnsw", quantization: "sq8", m: 8, efConstruction: 48, dyna: { efSearch: 32, seed: 7, rerank: true, rerankFactor: 2 } },
        { dims, metric: "ip", index: "hnsw", quantization: "binary", m: 8, efConstruction: 48, dyna: { efSearch: 32, seed: 9, heuristic: false, rerank: false } }
    ];

    for (let c = 0; c < configs.length; c++) {
        const cfg = configs[c];
        const idx = new V.VectorIndex(cfg);
        a.eq(idx.dims, dims);
        a.eq(idx.metric, cfg.metric);
        a.eq(idx.index, cfg.index);
        a.eq(idx.quantization, cfg.quantization);
        a.eq(idx.trained, true);
        a.eq(idx.size, 0);
        a.eq(idx.closed, false);

        const emptyRes = await idx.search(vecs.subarray(0, dims), 5);
        a.eq(emptyRes.ids.length, 0);
        a.eq(emptyRes.distances.length, 0);

        await idx.add(ids, vecs);
        a.eq(idx.size, n);
        a.eq(idx.has(1n), true);
        a.eq(idx.has(1), true);
        a.eq(idx.has(9999n), false);
        a.eq(idx.has(-1), false);

        const q0 = vecs.subarray(0, dims);
        const r = await idx.search(q0, 5);
        a.eq(r.ids.length, 5);
        a.eq(r.distances.length, 5);
        for (let i = 1; i < r.distances.length; i++) {
            a.ok(r.distances[i] >= r.distances[i - 1] - 1e-6);
        }
        if (cfg.quantization === "f32" && cfg.metric !== "ip") {
            a.eq(r.ids[0], 1n);
            a.near(r.distances[0], 0, 1e-4);
        }

        const qBatch = vecs.subarray(0, dims * 3);
        const br = await idx.searchBatch(qBatch, 4);
        a.eq(br.ids.length, 12);
        a.eq(br.distances.length, 12);
        a.eq(br.counts.length, 3);
        a.eq(br.counts[0], 4);

        const filterIds = new BigUint64Array([2n, 4n, 6n, 8n, 10n]);
        const fr = await idx.search(q0, 3, { filter: filterIds });
        a.eq(fr.ids.length, 3);
        for (const id of fr.ids) a.ok(filterIds.includes(id));

        const rb = new DS.RoaringBitmap();
        rb.add(3).add(5).add(7);
        const frRb = await idx.search(q0, 5, { filter: rb });
        a.eq(frRb.ids.length, 3);
        rb.close();

        const bs = new DS.BitSet({ size: 64 });
        bs.set(11).set(12);
        const frBs = await idx.search(q0, 5, { filter: bs });
        a.eq(frBs.ids.length, 2);
        bs.close();

        a.eq(idx.remove(new Uint32Array([1, 2, 2, 999])), 2);
        a.eq(idx.size, n - 2);
        a.eq(idx.has(1n), false);
        a.eq(idx.has(2n), false);

        const reAddVec = vecs.subarray(0, dims);
        await idx.add(new Uint32Array([1]), reAddVec);
        a.eq(idx.has(1n), true);
        a.eq(idx.size, n - 1);

        const p1 = new F.Path(tmpDir).join(`idx_${c}.vec`);
        const p2 = new F.Path(tmpDir).join(`idx_${c}_2.vec`);
        const sr = idx.save(p1);
        a.ok(sr.bytes > 0);
        const loaded = V.VectorIndex.load(p1, { mmap: c % 2 === 0 });
        a.eq(loaded.size, idx.size);
        a.eq(loaded.dims, dims);
        const rLoad = await loaded.search(q0, 5);
        a.deep(Array.from(rLoad.ids), Array.from((await idx.search(q0, 5)).ids));
        loaded.save(p2);
        a.deep(F.readBytes(p1), F.readBytes(p2));
        loaded.close();

        const p3 = new F.Path(tmpDir).join(`idx_${c}_off.vec`);
        await idx.saveOffload(p3);
        const loadedOff = await V.VectorIndex.loadOffload(p3);
        a.eq(loadedOff.size, idx.size);
        await loadedOff[Symbol.asyncDispose]();

        idx.dispose();
        a.eq(idx.closed, true);
        tr.hitN("roundtrip", 20, "VectorIndex:" + cfg.index + "/" + cfg.quantization);
    }
});

t.test("VectorIndex ivfpq train, add, search, remove, persist", async (a) => {
    const rng = makeRng(9002);
    const dims = 8;
    const nTrain = 260;
    const trainVecs = genVectors(rng, nTrain, dims);
    const idx = new V.VectorIndex({
        dims,
        metric: "l2",
        index: "ivfpq",
        quantization: "f32",
        dyna: { nlist: 4, nprobe: 4, pqM: 4, seed: 11, rerank: true, rerankFactor: 2 }
    });
    a.eq(idx.trained, false);
    await a.rejects(idx.add(new Uint32Array([1]), trainVecs.subarray(0, dims)), TypeError);
    a.eq((await idx.search(trainVecs.subarray(0, dims), 3)).ids.length, 0);

    await idx.train(trainVecs);
    a.eq(idx.trained, true);
    await a.rejects(idx.train(trainVecs), TypeError);

    const nAdd = 40;
    const ids = new Uint32Array(nAdd);
    for (let i = 0; i < nAdd; i++) ids[i] = i + 10;
    await idx.add(ids, trainVecs.subarray(0, nAdd * dims));
    a.eq(idx.size, nAdd);

    const res = await idx.search(trainVecs.subarray(0, dims), 5, { nprobe: 4, efSearch: 16 });
    a.eq(res.ids.length, 5);
    a.eq(res.ids[0], 10n);

    a.eq(idx.remove(new Uint32Array([10, 11])), 2);
    await idx.add(new Uint32Array([100, 101]), trainVecs.subarray(0, 2 * dims));
    a.eq(idx.size, nAdd);

    const p = new F.Path(tmpDir).join("ivfpq.vec");
    idx.save(p);
    const loaded = V.VectorIndex.load(p, { mmap: true });
    a.eq(loaded.trained, true);
    a.eq(loaded.size, nAdd);
    a.deep(Array.from((await loaded.search(trainVecs.subarray(0, dims), 3)).ids), Array.from((await idx.search(trainVecs.subarray(0, dims), 3)).ids));
    loaded.close();
    idx.close();
    tr.hitN("roundtrip", 40, "VectorIndex:ivfpq");
});

t.test("maxSim, maxSimBatch, rrf, muveraEncode parametric sweeps", (a) => {
    const rng = makeRng(9003);
    const iters = sanScale(120, 40);

    for (let i = 0; i < iters; i++) {
        const dim = 1 + rng.int(16);
        const nq = 1 + rng.int(5);
        const nd1 = 1 + rng.int(6);
        const nd2 = 1 + rng.int(6);
        const q = genVectors(rng, nq, dim);
        const d1 = genVectors(rng, nd1, dim);
        const d2 = genVectors(rng, nd2, dim);

        let ref1 = 0;
        for (let qi = 0; qi < nq; qi++) {
            let best = -Infinity;
            for (let di = 0; di < nd1; di++) {
                let dot = 0;
                for (let k = 0; k < dim; k++) dot += q[qi * dim + k] * d1[di * dim + k];
                if (dot > best) best = dot;
            }
            ref1 += best;
        }
        const ms1 = V.maxSim(q, d1, nq, nd1, dim);
        a.near(ms1, ref1, 1e-3);

        const docs = new Float32Array((nd1 + nd2) * dim);
        docs.set(d1, 0);
        docs.set(d2, nd1 * dim);
        const batch = V.maxSimBatch(q, docs, new Uint32Array([nd1, nd2]), nq, dim);
        a.eq(batch.length, 2);
        a.near(batch[0], ms1, 1e-4);
        a.near(batch[1], V.maxSim(q, d2, nq, nd2, dim), 1e-4);

        const l1 = [10, 20, 30, 10, 40];
        const l2 = new Uint32Array([30, 10, 50]);
        const l3 = new BigUint64Array([20n, 30n, 60n]);
        const rr = V.rrf([l1, l2, l3], { k: 60, weights: [1, 2, 0.5], limit: 4 });
        a.eq(rr.ids.length, 4);
        a.eq(rr.scores.length, 4);
        for (let j = 1; j < rr.scores.length; j++) {
            a.ok(rr.scores[j - 1] >= rr.scores[j]);
        }

        const reps = 1 + rng.int(4);
        const kSim = rng.int(3);
        const projDim = rng.bool() ? 0 : (1 + rng.int(dim));
        const encD = V.muveraEncode(d1, nd1, dim, { reps, kSim, projDim, seed: i, isQuery: false, fillEmpty: rng.bool() });
        const encQ = V.muveraEncode(q, nq, dim, { reps, kSim, projDim, seed: i, isQuery: true });
        const expectedLen = reps * (1 << kSim) * (projDim || dim);
        a.eq(encD.length, expectedLen);
        a.eq(encQ.length, expectedLen);
        tr.hitN("random", 4, "maxSim/rrf/muvera");
    }

    a.eq(V.maxSim(new Float32Array(0), new Float32Array(0), 0, 0, 4), 0);
    a.ok(Number.isNaN(V.maxSim(new Float32Array([NaN, 1]), new Float32Array([1, 1]), 1, 1, 2)));
    const zMuvera = V.muveraEncode(new Float32Array(0), 0, 4, { reps: 2, kSim: 2 });
    a.eq(zMuvera.length, 32);
    for (let i = 0; i < zMuvera.length; i++) a.eq(zMuvera[i], 0);
    tr.hitN("edge", 10, "vec.edge");
});

t.test("error matrix for VectorIndex and standalone functions", async (a) => {
    a.throws(() => new V.VectorIndex(null), TypeError);
    a.throws(() => new V.VectorIndex({}), TypeError);
    a.throws(() => new V.VectorIndex({ dims: 4, bogus: 1 }), TypeError);
    a.throws(() => new V.VectorIndex({ dims: 0 }), RangeError);
    a.throws(() => new V.VectorIndex({ dims: 4, index: "flat", m: 8 }), TypeError);
    a.throws(() => new V.VectorIndex({ dims: 4, index: "flat", dyna: { heuristic: false } }), TypeError);
    a.throws(() => new V.VectorIndex({ dims: 4, index: "hnsw", dyna: { nlist: 4 } }), TypeError);
    a.throws(() => new V.VectorIndex({ dims: 4, index: "ivfpq", quantization: "sq8" }), TypeError);

    const idx = new V.VectorIndex({ dims: 4, metric: "cosine", index: "flat" });
    await a.rejects(idx.add(new BigUint64Array([18446744073709551615n]), new Float32Array([1, 0, 0, 0])), RangeError);
    await a.rejects(idx.add(new Uint32Array([1]), new Float32Array([0, 0, 0, 0])), RangeError);
    await a.rejects(idx.add(new Uint32Array([1]), new Float32Array([NaN, 1, 0, 0])), RangeError);
    await a.rejects(idx.add(new Uint32Array([1, 1]), new Float32Array([1, 0, 0, 0, 1, 0, 0, 0])), RangeError);
    await a.rejects(idx.search(new Float32Array([1, 0, 0, 0]), 0), RangeError);
    await a.rejects(idx.search(new Float32Array([1, 0, 0, 0]), 1, { filter: new BigUint64Array([5n, 2n]) }), RangeError);
    await a.rejects(idx.search(new Float32Array([1, 0, 0, 0]), 1, { bogus: 1 }), TypeError);
    a.throws(() => idx.has("1"), TypeError);
    idx.close();
    a.throws(() => idx.has(1), TypeError);
    await a.rejects(idx.search(new Float32Array([1, 0, 0, 0]), 1), TypeError);

    a.throws(() => V.muveraEncode(new Float32Array([NaN, 1]), 1, 2), RangeError);
    a.throws(() => V.rrf([[1]], { k: 0 }), RangeError);
    tr.hitN("error", 24, "vec.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
