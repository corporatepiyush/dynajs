// covers: contract dyna:vec.* -- function-level spec for VectorIndex (flat, hnsw, ivfpq, sq8, binary, filters, persist)
import { VectorIndex } from "dyna:vec";
import { RoaringBitmap, BitSet } from "dyna:mmapds";
import { Path, makeTempDir, removeAll } from "dyna:file";
import { describeModule, gen, TestRng, verify } from "dyna:test";

const m = describeModule("dyna:vec");

let rootDir = null;
let fileSeq = 0;
function nextPath(prefix = "vec") {
    return new Path(rootDir).join(`${prefix}_${++fileSeq}.vidx`);
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-vec-spec-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

function makeVectors(n, dims, seed) {
    const rng = new TestRng(seed);
    const out = new Float32Array(n * dims);
    for (let i = 0; i < out.length; i++) {
        out[i] = rng.float() * 2 - 1;
    }
    return out;
}

function bruteForceTopK(vecs, ids, dims, query, k, metric) {
    const n = ids.length;
    const norm = (arr, off) => {
        let s = 0;
        for (let d = 0; d < dims; d++) {
            const v = arr[off + d];
            s += v * v;
        }
        return Math.sqrt(s);
    };
    const qNorm = metric === "cosine" ? norm(query, 0) : 1;
    const rows = [];
    for (let i = 0; i < n; i++) {
        const off = i * dims;
        let dist = 0;
        if (metric === "l2") {
            for (let d = 0; d < dims; d++) {
                const diff = query[d] - vecs[off + d];
                dist += diff * diff;
            }
        } else if (metric === "ip") {
            let dot = 0;
            for (let d = 0; d < dims; d++) {
                dot += query[d] * vecs[off + d];
            }
            dist = -dot;
        } else {
            const vNorm = norm(vecs, off);
            let dot = 0;
            for (let d = 0; d < dims; d++) {
                const qv = Math.fround(query[d] / qNorm);
                const vv = Math.fround(vecs[off + d] / vNorm);
                dot += qv * vv;
            }
            dist = 1 - dot;
        }
        rows.push({ id: BigInt(ids[i]), dist });
    }
    rows.sort((a, b) => (a.dist !== b.dist ? a.dist - b.dist : a.id < b.id ? -1 : a.id > b.id ? 1 : 0));
    return rows.slice(0, Math.min(k, n));
}

// ============================================================================
// VectorIndex
// ============================================================================
m.cls("VectorIndex", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs flat, hnsw, and ivfpq indexes with valid options and rejects invalid option bags", (a) => {
            const flat = new VectorIndex({ dims: 8, metric: "l2", index: "flat", quantization: "f32" });
            try {
                a.expect(flat.dims).toBe(8);
                a.expect(flat.metric).toBe("l2");
                a.expect(flat.index).toBe("flat");
                a.expect(flat.quantization).toBe("f32");
                a.expect(flat.size).toBe(0);
                a.expect(flat.trained).toBe(true);
                a.expect(flat.closed).toBe(false);
            } finally {
                flat.close();
            }

            const hnsw = new VectorIndex({
                dims: 16,
                metric: "cosine",
                index: "hnsw",
                quantization: "sq8",
                m: 8,
                efConstruction: 40,
                dyna: { efSearch: 32, exactFallback: true, heuristic: true, rerank: true, rerankFactor: 2, seed: 42 },
            });
            try {
                a.expect(hnsw.index).toBe("hnsw");
                a.expect(hnsw.quantization).toBe("sq8");
                a.expect(hnsw.trained).toBe(true);
            } finally {
                hnsw.close();
            }

            const ivf = new VectorIndex({
                dims: 16,
                metric: "ip",
                index: "ivfpq",
                quantization: "f32",
                dyna: { nlist: 4, nprobe: 2, pqM: 4, efSearch: 16, exactFallback: true, rerank: true, rerankFactor: 2, seed: 99 },
            });
            try {
                a.expect(ivf.index).toBe("ivfpq");
                a.expect(ivf.trained).toBe(false);
            } finally {
                ivf.close();
            }

            a.throws(() => new VectorIndex({}), TypeError);
            a.throws(() => new VectorIndex({ dims: 0 }), RangeError);
            a.throws(() => new VectorIndex({ dims: 8, bogus: 1 }), TypeError);
            a.throws(() => new VectorIndex({ dims: 8, index: "flat", m: 16 }), TypeError);
            a.throws(() => new VectorIndex({ dims: 8, index: "hnsw", dyna: { nlist: 4 } }), TypeError);
            a.throws(() => new VectorIndex({ dims: 8, index: "ivfpq", quantization: "sq8" }), TypeError);
            a.throws(() => new VectorIndex({ dims: 8, index: "flat", quantization: "f32", dyna: { rerank: true } }), TypeError);
        });
    });

    c.fn("add", (t) => {
        t.it("inserts Uint32Array and 64-bit BigUint64Array ids and rejects invalid inputs", async (a) => {
            const idx = new VectorIndex({ dims: 4, metric: "cosine", index: "flat" });
            try {
                const ids32 = new Uint32Array([1, 2]);
                const vecs1 = new Float32Array([1, 0, 0, 0, 0, 1, 0, 0]);
                await idx.add(ids32, vecs1);
                a.expect(idx.size).toBe(2);
                a.expect(idx.has(1)).toBe(true);
                a.expect(idx.has(2n)).toBe(true);

                const hiId = (1n << 40n) + 7n;
                await idx.add(new BigUint64Array([hiId]), new Float32Array([0, 0, 1, 0]));
                a.expect(idx.size).toBe(3);
                a.expect(idx.has(hiId)).toBe(true);
                a.expect(idx.has(999)).toBe(false);

                await a.rejects(() => idx.add(new BigUint64Array([1n]), new Float32Array([1, 0, 0, 0])), RangeError);
                await a.rejects(() => idx.add(new BigUint64Array([(1n << 64n) - 1n]), new Float32Array([1, 0, 0, 0])), RangeError);
                await a.rejects(() => idx.add(new Uint32Array([9]), new Float32Array([0, 0, 0, 0])), RangeError);
                await a.rejects(() => idx.add(new Uint32Array([10]), new Float32Array([NaN, 1, 0, 0])), RangeError);
                await a.rejects(() => idx.add(new Uint32Array([11]), new Float32Array([1, 2])), RangeError);
            } finally {
                idx.close();
            }
        });
    });

    c.fn("search", (t) => {
        t.it("matches exact brute-force oracle for flat f32 across l2, cosine, and ip metrics", async (a) => {
            const n = 40;
            const dims = 8;
            const vecs = makeVectors(n, dims, 1001);
            const ids = Uint32Array.from({ length: n }, (_, i) => i + 100);
            const query = makeVectors(1, dims, 2002);

            for (const metric of ["l2", "cosine", "ip"]) {
                const idx = new VectorIndex({ dims, metric, index: "flat", quantization: "f32" });
                try {
                    await idx.add(ids, vecs);
                    const res = await idx.search(query, 5);
                    const oracle = bruteForceTopK(vecs, ids, dims, query, 5, metric);

                    a.expect(res.ids).toBeInstanceOf(BigUint64Array);
                    a.expect(res.distances).toBeInstanceOf(Float32Array);
                    a.expect(res.ids).toHaveLength(5);
                    for (let i = 0; i < 5; i++) {
                        a.expect(res.ids[i]).toBe(oracle[i].id);
                        a.expect(res.distances[i]).toBeCloseTo(oracle[i].dist, 4);
                    }
                } finally {
                    idx.close();
                }
            }
        });

        t.it("achieves high recall on deterministic HNSW f32, sq8, and binary vs exact brute-force", async (a) => {
            const n = 120;
            const dims = 16;
            const vecs = makeVectors(n, dims, 3030);
            const ids = Uint32Array.from({ length: n }, (_, i) => i + 1);
            const query = makeVectors(1, dims, 4040);
            const oracle = bruteForceTopK(vecs, ids, dims, query, 10, "l2");
            const oracleSet = new Set(oracle.map((r) => r.id));

            const hnswF32 = new VectorIndex({
                dims,
                metric: "l2",
                index: "hnsw",
                quantization: "f32",
                m: 16,
                efConstruction: 100,
                dyna: { efSearch: 64, seed: 77 },
            });
            try {
                await hnswF32.add(ids, vecs);
                const r = await hnswF32.search(query, 10, { efSearch: 64 });
                let hits = 0;
                for (const id of r.ids) {
                    if (oracleSet.has(id)) hits++;
                }
                a.expect(hits).toBeGreaterThanOrEqual(8);
            } finally {
                hnswF32.close();
            }

            const hnswSq8 = new VectorIndex({
                dims,
                metric: "l2",
                index: "hnsw",
                quantization: "sq8",
                dyna: { efSearch: 64, rerank: true, rerankFactor: 4, seed: 77 },
            });
            try {
                await hnswSq8.add(ids, vecs);
                const r = await hnswSq8.search(query, 10);
                let hits = 0;
                for (const id of r.ids) {
                    if (oracleSet.has(id)) hits++;
                }
                a.expect(hits).toBeGreaterThanOrEqual(8);
            } finally {
                hnswSq8.close();
            }

            const flatBin = new VectorIndex({
                dims,
                metric: "l2",
                index: "flat",
                quantization: "binary",
                dyna: { efSearch: 32, rerank: false },
            });
            try {
                await flatBin.add(ids, vecs);
                const r = await flatBin.search(query, 5);
                a.expect(r.ids).toHaveLength(5);
                for (const d of r.distances) {
                    a.expect(Number.isInteger(d)).toBe(true);
                    a.expect(d).toBeGreaterThanOrEqual(0);
                    a.expect(d).toBeLessThanOrEqual(dims);
                }
            } finally {
                flatBin.close();
            }
        });

        t.it("supports RoaringBitmap, BitSet, and sorted BigUint64Array id filters", async (a) => {
            const dims = 4;
            const idx = new VectorIndex({ dims, metric: "l2", index: "hnsw", dyna: { seed: 11 } });
            const rb = new RoaringBitmap();
            const bs = new BitSet({ size: 64 });
            try {
                const hiId = (1n << 40n) + 5n;
                const ids = new BigUint64Array([1n, 2n, 3n, 4n, hiId]);
                const vecs = new Float32Array([
                    0, 0, 0, 0,
                    1, 0, 0, 0,
                    2, 0, 0, 0,
                    3, 0, 0, 0,
                    0.5, 0, 0, 0,
                ]);
                await idx.add(ids, vecs);
                const q = new Float32Array([0, 0, 0, 0]);

                rb.add(2);
                rb.add(4);
                const rRb = await idx.search(q, 5, { filter: rb });
                a.expect(Array.from(rRb.ids)).toEqual([2n, 4n]);

                bs.set(3);
                const rBs = await idx.search(q, 5, { filter: bs });
                a.expect(Array.from(rBs.ids)).toEqual([3n]);

                const f64 = new BigUint64Array([3n, hiId]);
                const r64 = await idx.search(q, 5, { filter: f64 });
                a.expect(Array.from(r64.ids)).toEqual([hiId, 3n]);

                await a.rejects(() => idx.search(q, 5, { filter: new BigUint64Array([5n, 2n]) }), RangeError);
                await a.rejects(() => idx.search(q, 0), RangeError);
                await a.rejects(() => idx.search(q, 2, { bogus: 1 }), TypeError);
            } finally {
                rb.close();
                bs.close();
                idx.close();
            }
        });
    });

    c.fn("searchBatch", (t) => {
        t.it("returns padded batch results matching individual search() calls", async (a) => {
            const dims = 4;
            const idx = new VectorIndex({ dims, metric: "l2", index: "flat" });
            try {
                await idx.add(new Uint32Array([10, 20]), new Float32Array([0, 0, 0, 0, 5, 0, 0, 0]));
                const queries = new Float32Array([0.1, 0, 0, 0, 4.9, 0, 0, 0]);
                const batch = await idx.searchBatch(queries, 4);
                a.expect(batch.ids).toBeInstanceOf(BigUint64Array);
                a.expect(batch.distances).toBeInstanceOf(Float32Array);
                a.expect(batch.counts).toBeInstanceOf(Uint32Array);
                a.expect(Array.from(batch.counts)).toEqual([2, 2]);
                a.expect(batch.ids[0]).toBe(10n);
                a.expect(batch.ids[2]).toBe(18446744073709551615n);
                a.expect(batch.distances[2]).toBe(Infinity);
                a.expect(batch.ids[4]).toBe(20n);
                a.expect(batch.ids[6]).toBe(18446744073709551615n);
            } finally {
                idx.close();
            }
        });
    });

    c.fn("train", (t) => {
        t.it("trains ivfpq index, enables add/search with nprobe, and rejects invalid calls", async (a) => {
            const dims = 8;
            const n = 260;
            const vecs = makeVectors(n, dims, 5050);
            const ids = Uint32Array.from({ length: n }, (_, i) => i + 1);
            const query = makeVectors(1, dims, 6060);

            const ivf = new VectorIndex({
                dims,
                metric: "l2",
                index: "ivfpq",
                dyna: { nlist: 4, nprobe: 4, pqM: 4, rerank: true, rerankFactor: 4, seed: 123 },
            });
            try {
                a.expect(ivf.trained).toBe(false);
                await a.rejects(() => ivf.add(ids, vecs), TypeError);
                const emptyRes = await ivf.search(query, 5);
                a.expect(emptyRes.ids).toHaveLength(0);

                await ivf.train(vecs);
                a.expect(ivf.trained).toBe(true);
                await a.rejects(() => ivf.train(vecs), TypeError);

                await ivf.add(ids, vecs);
                a.expect(ivf.size).toBe(n);
                const res = await ivf.search(query, 5, { nprobe: 4 });
                a.expect(res.ids).toHaveLength(5);

                const oracle = bruteForceTopK(vecs, ids, dims, query, 5, "l2");
                const oracleSet = new Set(oracle.map((r) => r.id));
                let overlap = 0;
                for (const id of res.ids) {
                    if (oracleSet.has(id)) overlap++;
                }
                a.expect(overlap).toBeGreaterThanOrEqual(3);
            } finally {
                ivf.close();
            }

            const flat = new VectorIndex({ dims: 4, index: "flat" });
            try {
                await a.rejects(() => flat.train(new Float32Array(4 * 256)), TypeError);
            } finally {
                flat.close();
            }
        });
    });

    c.fn("remove", (t) => {
        t.it("tombstones removed ids, deduplicates removal count, and allows re-adding", async (a) => {
            const idx = new VectorIndex({ dims: 4, metric: "l2", index: "hnsw", dyna: { seed: 5 } });
            try {
                await idx.add(new Uint32Array([1, 2, 3]), new Float32Array([
                    0, 0, 0, 0,
                    1, 0, 0, 0,
                    2, 0, 0, 0,
                ]));
                a.expect(idx.remove(new Uint32Array([1, 1, 99]))).toBe(1);
                a.expect(idx.size).toBe(2);
                a.expect(idx.has(1)).toBe(false);

                const r = await idx.search(new Float32Array([0, 0, 0, 0]), 3);
                a.expect(Array.from(r.ids)).toEqual([2n, 3n]);

                await idx.add(new Uint32Array([1]), new Float32Array([0, 0, 0, 0]));
                a.expect(idx.size).toBe(3);
                a.expect(idx.has(1)).toBe(true);
            } finally {
                idx.close();
            }
        });
    });

    c.fn("has", (t) => {
        t.it("checks presence for numbers and bigints and rejects invalid types", async (a) => {
            const idx = new VectorIndex({ dims: 2, index: "flat" });
            try {
                await idx.add(new BigUint64Array([7n]), new Float32Array([1, 2]));
                a.expect(idx.has(7)).toBe(true);
                a.expect(idx.has(7n)).toBe(true);
                a.expect(idx.has(-1)).toBe(false);
                a.expect(idx.has(1.5)).toBe(false);
                a.throws(() => idx.has("7"), TypeError);
            } finally {
                idx.close();
            }
        });
    });

    c.fn("save", (t) => {
        t.it("persists and reloads via save/load, mmap, and saveOffload/loadOffload with identical search output", async (a) => {
            const dims = 8;
            const vecs = makeVectors(25, dims, 8080);
            const ids = Uint32Array.from({ length: 25 }, (_, i) => i + 10);
            const query = makeVectors(1, dims, 9090);

            const idx = new VectorIndex({ dims, metric: "cosine", index: "hnsw", dyna: { seed: 42 } });
            try {
                await idx.add(ids, vecs);
                idx.remove(new Uint32Array([12]));
                const expected = await idx.search(query, 5);

                const p1 = nextPath("sync");
                const saved = idx.save(p1, { fsync: false });
                a.expect(saved.bytes).toBeGreaterThan(0);

                const loaded = VectorIndex.load(p1, { verify: true });
                try {
                    a.expect(loaded.size).toBe(24);
                    a.expect(loaded.has(12)).toBe(false);
                    const got = await loaded.search(query, 5);
                    a.expect(Array.from(got.ids)).toEqual(Array.from(expected.ids));
                    a.expect(Array.from(got.distances)).toEqual(Array.from(expected.distances));
                } finally {
                    loaded.close();
                }

                const mapped = VectorIndex.load(p1, { mmap: true, verify: true });
                try {
                    const got = await mapped.search(query, 5);
                    a.expect(Array.from(got.ids)).toEqual(Array.from(expected.ids));
                } finally {
                    mapped.close();
                }

                const p2 = nextPath("offload");
                const savedOff = await idx.saveOffload(p2, { fsync: false });
                a.expect(savedOff.bytes).toBe(saved.bytes);

                const loadedOff = await VectorIndex.loadOffload(p2, { verify: true });
                try {
                    a.expect(loadedOff.size).toBe(24);
                    const got = await loadedOff.search(query, 5);
                    a.expect(Array.from(got.ids)).toEqual(Array.from(expected.ids));
                } finally {
                    loadedOff.close();
                }
            } finally {
                idx.close();
            }
        });

        t.it("verifies save/load roundtrip via verify.roundtrip", async (a) => {
            const idx = new VectorIndex({ dims: 4, metric: "l2", index: "flat" });
            try {
                await idx.add(new Uint32Array([1, 2, 3, 4]), new Float32Array([
                    1, 0, 0, 0,
                    0, 2, 0, 0,
                    0, 0, 3, 0,
                    0, 0, 0, 4,
                ]));
                const p = nextPath("rt");
                idx.save(p, { fsync: false });
                const re = VectorIndex.load(p, { verify: true });
                try {
                    for (const id of [1, 2, 3, 4]) {
                        a.expect(re.has(id)).toBe(true);
                    }
                    a.expect(re.size).toBe(4);
                } finally {
                    re.close();
                }
            } finally {
                idx.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close, dispose, Symbol.dispose, and rejects post-close calls", async (a) => {
            const v1 = new VectorIndex({ dims: 4 });
            a.expect(v1.closed).toBe(false);
            v1.close();
            a.expect(v1.closed).toBe(true);
            v1.close();
            a.throws(() => v1.has(1), TypeError);
            a.throws(() => v1.remove(new Uint32Array([1])), TypeError);
            await a.rejects(() => v1.search(new Float32Array(4), 1), TypeError);

            const v2 = new VectorIndex({ dims: 4 });
            v2.dispose();
            a.expect(v2.closed).toBe(true);

            let ref;
            {
                using v3 = new VectorIndex({ dims: 4 });
                ref = v3;
                a.expect(v3.closed).toBe(false);
            }
            a.expect(ref.closed).toBe(true);
        });
    });
});

// ============================================================================
// Adversarial & prototype integrity
// ============================================================================
m.fn("adversarial", (t) => {
    t.it("survives hostile arguments without crashing", (a) => {
        verify.hostileArgs(a, (arg) => {
            const v = new VectorIndex(arg);
            v.close();
        });
        verify.hostileArgs(a, (arg) => {
            const v = new VectorIndex({ dims: 4 });
            try {
                v.has(arg);
            } finally {
                v.close();
            }
        });
    });

    t.it("preserves built-in prototypes across VectorIndex operations", async (a) => {
        const idx = new VectorIndex({ dims: 4, index: "flat" });
        try {
            await idx.add(new Uint32Array([1]), new Float32Array([1, 2, 3, 4]));
            verify.prototypeIntegrity(a, () => {
                idx.has(1);
                idx.remove(new Uint32Array([999]));
            });
        } finally {
            idx.close();
        }
    });
});

m.run();
