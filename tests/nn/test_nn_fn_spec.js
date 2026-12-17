// covers: contract dyna:nn.* -- function-level spec for Tensor, matmul, quantize, SafeTensors, Bert/CrossEncoder
import {
    Tensor,
    matmul,
    matmulInto,
    quantize,
    dequantize,
    kernel,
    SafeTensors,
    loadSafetensors,
    BertEncoder,
    CrossEncoder,
} from "dyna:nn";
import { writeFile, Path, makeTempDir, removeAll } from "dyna:file";
import { describeModule, gen, verify } from "dyna:test";
import { reseed, vec, makeWeights, safetensorsBytes, TINY_CONFIG } from "../lib/nn-fixture.js";

const m = describeModule("dyna:nn");

let rootDir = null;
let fileSeq = 0;
function writeTempBytes(prefix, bytes) {
    const p = new Path(rootDir).join(`${prefix}_${++fileSeq}.safetensors`);
    writeFile(p, bytes);
    return p.toString();
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-nn-spec-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

function refMatmul(a, b, M, N, K, { transA = false, transB = true, alpha = 1 } = {}) {
    const out = new Float32Array(M * N);
    for (let i = 0; i < M; i++) {
        for (let j = 0; j < N; j++) {
            let s = 0;
            for (let k = 0; k < K; k++) {
                const av = transA ? a[k * M + i] : a[i * K + k];
                const bv = transB ? b[j * K + k] : b[k * N + j];
                s += av * bv;
            }
            out[i * N + j] = alpha * s;
        }
    }
    return out;
}

function makeCrossEncoderWeights(cfg, numLabels) {
    const W = makeWeights(cfg);
    const H = cfg.hidden_size;
    W["pooler.dense.weight"] = { shape: [H, H], data: vec(H * H, -0.25, 0.25) };
    W["pooler.dense.bias"] = { shape: [H], data: vec(H, -0.1, 0.1) };
    W["classifier.weight"] = { shape: [numLabels, H], data: vec(numLabels * H, -0.25, 0.25) };
    W["classifier.bias"] = { shape: [numLabels], data: vec(numLabels, -0.1, 0.1) };
    return W;
}

// ============================================================================
// Tensor
// ============================================================================
m.cls("Tensor", (c) => {
    c.fn("constructor", (t) => {
        t.it("allocates zero-filled tensors across all dtypes and validates shapes", (a) => {
            const specs = [
                [[], "f32", 1, 4],
                [[2, 3], "f32", 6, 24],
                [[4], "f16", 4, 8],
                [[4], "bf16", 4, 8],
                [[5], "i8", 5, 5],
                [[2, 32], "q8_0", 64, 68],
                [[2, 32], "q4_0", 64, 36],
            ];
            for (const [shape, dtype, size, byteLength] of specs) {
                const t0 = new Tensor(shape, dtype);
                try {
                    a.expect(t0.dtype).toBe(dtype);
                    a.expect(t0.shape).toEqual(shape);
                    a.expect(t0.size).toBe(size);
                    a.expect(t0.byteLength).toBe(byteLength);
                    a.expect(t0.closed).toBe(false);
                    const s1 = t0.shape;
                    const s2 = t0.shape;
                    a.expect(s1).not.toBe(s2);
                    const f32 = t0.toFloat32Array();
                    a.expect(f32).toHaveLength(size);
                    for (let i = 0; i < size; i++) {
                        a.expect(f32[i] === 0).toBe(true);
                    }
                } finally {
                    t0.close();
                }
            }

            a.throws(() => new Tensor("bad"), TypeError);
            a.throws(() => new Tensor([4], "f64"), RangeError);
            a.throws(() => new Tensor([-1], "f32"), RangeError);
            a.throws(() => new Tensor([30], "q8_0"), RangeError);
            a.throws(() => new Tensor([1, 1, 1, 1, 1, 1, 1, 1, 1], "f32"), RangeError);
        });
    });

    c.fn("from", (t) => {
        t.it("builds tensors from JS arrays and TypedArrays across dtypes", (a) => {
            const t1 = Tensor.from([1.5, -2.5, 3.0, 4.0], [2, 2], "f32");
            try {
                a.expect(Array.from(t1.toFloat32Array())).toEqual([1.5, -2.5, 3.0, 4.0]);
            } finally {
                t1.close();
            }

            const tF16 = Tensor.from(new Float32Array([0.5, -1.0, 2.0, 4.0]), undefined, "f16");
            try {
                a.expect(tF16.shape).toEqual([4]);
                a.expect(Array.from(tF16.toFloat32Array())).toEqual([0.5, -1.0, 2.0, 4.0]);
            } finally {
                tF16.close();
            }

            const tBf16 = Tensor.from(new Int16Array([1, -2, 3, -4]), [2, 2], "bf16");
            try {
                a.expect(Array.from(tBf16.toFloat32Array())).toEqual([1, -2, 3, -4]);
            } finally {
                tBf16.close();
            }

            const vals32 = Float32Array.from({ length: 32 }, (_, i) => (i - 16) * 0.25);
            const tQ8 = Tensor.from(vals32, [32], "q8_0");
            try {
                a.expect(tQ8.byteLength).toBe(34);
                const deq = tQ8.toFloat32Array();
                for (let i = 0; i < 32; i++) {
                    a.expect(deq[i]).toBeCloseTo(vals32[i], 1);
                }
            } finally {
                tQ8.close();
            }

            a.throws(() => Tensor.from([1, 2], [3], "f32"), RangeError);
            a.throws(() => Tensor.from(new BigInt64Array([1n]), [1], "f32"), TypeError);
            a.throws(() => Tensor.from(new Uint8ClampedArray([1]), [1], "f32"), TypeError);
            const badQ = new Float32Array(32);
            badQ[0] = NaN;
            a.throws(() => Tensor.from(badQ, [32], "q8_0"), RangeError);
        });
    });

    c.fn("fromBytes", (t) => {
        t.it("roundtrips raw little-endian bytes via toBytes() and verify.roundtrip", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-50, 50), { min: 4, max: 16 }),
                trials: 12,
                seed: 202602,
                encode: (arr) => {
                    const t0 = Tensor.from(arr, [arr.length], "f32");
                    try {
                        return { bytes: t0.toBytes(), len: arr.length };
                    } finally {
                        t0.close();
                    }
                },
                decode: ({ bytes, len }) => {
                    const t1 = Tensor.fromBytes(bytes, [len], "f32");
                    try {
                        return Array.from(t1.toFloat32Array());
                    } finally {
                        t1.close();
                    }
                },
            });

            a.throws(() => Tensor.fromBytes(new Uint8Array(3), [1], "f32"), RangeError);
        });
    });

    c.fn("close", (t) => {
        t.it("supports close, dispose, Symbol.dispose, and rejects post-close access", (a) => {
            const t1 = new Tensor([4], "f32");
            a.expect(t1.closed).toBe(false);
            t1.close();
            a.expect(t1.closed).toBe(true);
            t1.close();
            a.throws(() => t1.toFloat32Array(), TypeError);
            a.throws(() => t1.toBytes(), TypeError);

            const t2 = new Tensor([4], "f32");
            t2.dispose();
            a.expect(t2.closed).toBe(true);

            let ref;
            {
                using t3 = new Tensor([4], "f32");
                ref = t3;
                a.expect(t3.closed).toBe(false);
            }
            a.expect(ref.closed).toBe(true);
        });
    });
});

// ============================================================================
// Top-level compute functions: kernel, matmul, matmulInto, quantize, dequantize
// ============================================================================
m.fn("kernel", (t) => {
    t.it("reports a valid SIMD kernel tier string", (a) => {
        const k = kernel();
        const valid = ["scalar", "neon", "neon+dotprod", "avx2", "avx2+vnni", "avx512"];
        a.expect(valid).toContain(k);
    });
});

m.fn("matmul", (t) => {
    t.it("matches JS reference oracle across transA, transB, alpha, threads, and f16/bf16/q8_0/q4_0", async (a) => {
        reseed(101);
        const M = 4;
        const K = 32;
        const N = 6;
        const aData = vec(M * K, -1, 1);
        const bData = vec(N * K, -1, 1);

        const ta = Tensor.from(aData, [M, K], "f32");
        const tb = Tensor.from(bData, [N, K], "f32");
        const tbNoT = Tensor.from(bData, [K, N], "f32");
        const taT = Tensor.from(aData, [K, M], "f32");
        const tbF16 = Tensor.from(bData, [N, K], "f16");
        const tbBf16 = Tensor.from(bData, [N, K], "bf16");
        const tbQ8 = await quantize(tb, "q8_0");
        const tbQ4 = await quantize(tb, "q4_0");
        try {
            const c1 = await matmul(ta, tb, { transA: false, transB: true, alpha: 0.5, threads: 1 });
            try {
                const want = refMatmul(aData, bData, M, N, K, { transA: false, transB: true, alpha: 0.5 });
                a.expect(c1.shape).toEqual([M, N]);
                a.expect(c1.toFloat32Array()).toBeAllClose(want, 1e-4, 1e-4);
            } finally {
                c1.close();
            }

            const c2 = await matmul(taT, tbNoT, { transA: true, transB: false, alpha: 1.0 });
            try {
                const want = refMatmul(aData, bData, M, N, K, { transA: true, transB: false, alpha: 1.0 });
                a.expect(c2.toFloat32Array()).toBeAllClose(want, 1e-4, 1e-4);
            } finally {
                c2.close();
            }

            const wantBase = refMatmul(aData, bData, M, N, K, { transA: false, transB: true, alpha: 1.0 });

            const cF16 = await matmul(ta, tbF16);
            try {
                a.expect(cF16.toFloat32Array()).toBeAllClose(wantBase, 2e-2, 2e-2);
            } finally {
                cF16.close();
            }

            const cBf16 = await matmul(ta, tbBf16);
            try {
                a.expect(cBf16.toFloat32Array()).toBeAllClose(wantBase, 5e-2, 5e-2);
            } finally {
                cBf16.close();
            }

            const cQ8 = await matmul(ta, tbQ8);
            try {
                a.expect(cQ8.toFloat32Array()).toBeAllClose(wantBase, 5e-2, 5e-2);
            } finally {
                cQ8.close();
            }

            const cQ4 = await matmul(ta, tbQ4);
            try {
                a.expect(cQ4.toFloat32Array()).toBeAllClose(wantBase, 0.5, 0.5);
            } finally {
                cQ4.close();
            }

            await a.rejects(() => matmul(ta, tb, { bogus: 1 }), TypeError);
            await a.rejects(() => matmul("not-tensor", tb), TypeError);
            const badRank = new Tensor([K], "f32");
            try {
                await a.rejects(() => matmul(badRank, tb), RangeError);
            } finally {
                badRank.close();
            }
        } finally {
            ta.close();
            tb.close();
            tbNoT.close();
            taT.close();
            tbF16.close();
            tbBf16.close();
            tbQ8.close();
            tbQ4.close();
        }
    });
});

m.fn("matmulInto", (t) => {
    t.it("accumulates alpha*a*b + beta*out and ignores NaN in out when beta is 0", async (a) => {
        const ta = Tensor.from([1, 2, 3, 4], [2, 2], "f32");
        const tb = Tensor.from([5, 6, 7, 8], [2, 2], "f32");
        const out = Tensor.from([NaN, NaN, NaN, NaN], [2, 2], "f32");
        try {
            const ret = await matmulInto(out, ta, tb, { transB: true, alpha: 1, beta: 0 });
            a.expect(ret).toBe(out);
            a.expect(Array.from(out.toFloat32Array())).toEqual([17, 23, 39, 53]);

            await matmulInto(out, ta, tb, { transB: true, alpha: 2, beta: 0.5 });
            a.expect(Array.from(out.toFloat32Array())).toEqual([42.5, 57.5, 97.5, 132.5]);

            await a.rejects(() => matmulInto(ta, ta, tb), TypeError);
            await a.rejects(() => matmulInto(out, ta, tb, { bogus: 1 }), TypeError);
        } finally {
            ta.close();
            tb.close();
            out.close();
        }
    });
});

m.fn("quantize", (t) => {
    t.it("quantizes and dequantizes q8_0 and q4_0 tensors and rejects non-finite values", async (a) => {
        reseed(202);
        const src = vec(64, -2, 2);
        const tSrc = Tensor.from(src, [2, 32], "f32");
        try {
            const q8 = await quantize(tSrc, "q8_0");
            const d8 = await dequantize(q8);
            try {
                a.expect(q8.dtype).toBe("q8_0");
                a.expect(d8.dtype).toBe("f32");
                a.expect(d8.shape).toEqual([2, 32]);
                a.expect(d8.toFloat32Array()).toBeAllClose(src, 0.05, 0.05);
            } finally {
                q8.close();
                d8.close();
            }

            const q4 = await quantize(tSrc, "q4_0");
            const d4 = await dequantize(q4);
            try {
                a.expect(q4.dtype).toBe("q4_0");
                a.expect(d4.dtype).toBe("f32");
                a.expect(d4.toFloat32Array()).toBeAllClose(src, 0.5, 0.5);
            } finally {
                q4.close();
                d4.close();
            }

            const nanData = new Float32Array(32);
            nanData[5] = Infinity;
            const tNan = Tensor.from(nanData, [32], "f32");
            try {
                await a.rejects(() => quantize(tNan, "q8_0"), RangeError);
            } finally {
                tNan.close();
            }
        } finally {
            tSrc.close();
        }
    });
});

// ============================================================================
// SafeTensors & loadSafetensors
// ============================================================================
m.cls("SafeTensors", (c) => {
    c.fn("constructor", (t) => {
        t.it("refuses direct construction via private constructor", (a) => {
            a.throws(() => new SafeTensors(), TypeError);
        });
    });

    c.fn("loadSafetensors", (t) => {
        t.it("loads mmap and copy modes, exposes names/metadata/info/get/tensors, and outlives close()", async (a) => {
            const bytes = safetensorsBytes(
                {
                    w_f32: { dtype: "F32", shape: [2, 2], data: new Float32Array([1, 2, 3, 4]) },
                    w_i64: { dtype: "I64", shape: [1], bytes: new Uint8Array(8) },
                },
                { format: "pt", author: "spec" }
            );
            const path = writeTempBytes("st_basic", bytes);

            const st = await loadSafetensors(path);
            let aliased;
            try {
                a.expect(st.closed).toBe(false);
                a.expect(st.byteLength).toBe(bytes.byteLength);
                a.expect(st.names).toEqual(["w_f32", "w_i64"]);
                a.expect(Object.getPrototypeOf(st.metadata)).toBeNull();
                a.expect(st.metadata.format).toBe("pt");
                a.expect(st.has("w_f32")).toBe(true);
                a.expect(st.has("missing")).toBe(false);

                const info = st.info("w_i64");
                a.expect(info).toEqual({ dtype: "I64", shape: [1], byteLength: 8 });
                a.expect(st.info("missing")).toBeUndefined();

                a.throws(() => st.get("w_i64"), TypeError);
                a.throws(() => st.get("missing"), RangeError);

                aliased = st.get("w_f32");
                a.expect(Array.from(aliased.toFloat32Array())).toEqual([1, 2, 3, 4]);

                const all = st.tensors();
                a.expect(Object.getPrototypeOf(all)).toBeNull();
                a.expect(Object.keys(all)).toEqual(["w_f32"]);
                all.w_f32.close();
            } finally {
                st.close();
            }
            a.expect(st.closed).toBe(true);
            try {
                a.expect(Array.from(aliased.toFloat32Array())).toEqual([1, 2, 3, 4]);
            } finally {
                aliased.close();
            }

            const stCopy = await loadSafetensors(path, { copy: true });
            try {
                a.expect(stCopy.names).toEqual(["w_f32", "w_i64"]);
            } finally {
                stCopy.dispose();
            }
            a.expect(stCopy.closed).toBe(true);

            const badPath = writeTempBytes("st_corrupt", new Uint8Array([99, 0, 0, 0, 0, 0, 0, 0, 123]));
            await a.rejects(() => loadSafetensors(badPath), SyntaxError);
            await a.rejects(() => loadSafetensors(path + ".does-not-exist"), Error);
            await a.rejects(() => loadSafetensors(path, { bogus: 1 }), TypeError);
        });
    });
});

// ============================================================================
// BertEncoder
// ============================================================================
m.cls("BertEncoder", (c) => {
    c.fn("constructor", (t) => {
        t.it("refuses direct construction via private constructor", (a) => {
            a.throws(() => new BertEncoder(), TypeError);
        });
    });

    c.fn("create", (t) => {
        t.it("creates encoders across weight modes, pooling, normalize, ragged batches, and rejects invalid configs", async (a) => {
            reseed(303);
            const cfg32 = { ...TINY_CONFIG, hidden_size: 32, intermediate_size: 64, num_hidden_layers: 1, hidden_act: "gelu_new" };
            const W = makeWeights(cfg32);
            const path = writeTempBytes("bert32", safetensorsBytes(W));
            const st = await loadSafetensors(path);
            try {
                const enc = await BertEncoder.create(st, cfg32, { prefix: "", weights: "native" });
                try {
                    a.expect(enc.dim).toBe(32);
                    a.expect(enc.maxSequence).toBe(cfg32.max_position_embeddings);
                    a.expect(enc.layers).toBe(1);
                    a.expect(enc.vocabSize).toBe(cfg32.vocab_size);
                    a.expect(enc.closed).toBe(false);

                    const eMean = await enc.embed([1, 5, 9, 2], { pooling: "mean", normalize: true, threads: 1 });
                    a.expect(eMean).toBeInstanceOf(Float32Array);
                    a.expect(eMean).toHaveLength(32);
                    a.expect(enc.workBytes).toBeGreaterThan(0);

                    let normSq = 0;
                    for (const v of eMean) normSq += v * v;
                    a.expect(Math.sqrt(normSq)).toBeCloseTo(1.0, 4);

                    const eCls = await enc.embed([1, 5, 9, 2], { pooling: "cls", normalize: false });
                    a.expect(eCls).toHaveLength(32);

                    const eRagged = await enc.embed([[1, 5, 2], [3, 4, 6, 7, 2]], {
                        batch: 2,
                        tokenTypeIds: [[0, 0, 0], [0, 0, 1, 1, 1]],
                        attentionMask: [[1, 1, 1], [1, 1, 1, 1, 1]],
                    });
                    a.expect(eRagged).toHaveLength(64);

                    await a.rejects(() => enc.embed([cfg32.vocab_size + 5]), RangeError);
                    await a.rejects(() => enc.embed([1, 2], { bogus: 1 }), TypeError);
                } finally {
                    enc.close();
                }

                const encQ8 = await BertEncoder.create(st, cfg32, { weights: "q8_0" });
                try {
                    const outQ8 = await encQ8.embed([1, 5, 9, 2]);
                    a.expect(outQ8).toHaveLength(32);
                } finally {
                    encQ8.dispose();
                }

                await a.rejects(() => BertEncoder.create(st, { ...cfg32, model_type: "roberta" }), RangeError);
                await a.rejects(() => BertEncoder.create(st, { ...cfg32, position_embedding_type: "relative" }), RangeError);
                await a.rejects(() => BertEncoder.create(st, cfg32, { prefix: "roberta." }), RangeError);
            } finally {
                st.close();
            }
        });
    });
});

// ============================================================================
// CrossEncoder
// ============================================================================
m.cls("CrossEncoder", (c) => {
    c.fn("constructor", (t) => {
        t.it("refuses direct construction via private constructor", (a) => {
            a.throws(() => new CrossEncoder(), TypeError);
        });
    });

    c.fn("score", (t) => {
        t.it("computes raw logits and sigmoid probabilities matching 1/(1+exp(-x))", async (a) => {
            reseed(404);
            const cfg = { ...TINY_CONFIG, num_labels: 2, id2label: { "0": "neg", "1": "pos" } };
            const W = makeCrossEncoderWeights(cfg, 2);
            const path = writeTempBytes("cross", safetensorsBytes(W));
            const st = await loadSafetensors(path);
            try {
                const ce = await CrossEncoder.create(st, cfg, { prefix: "", weights: "f32" });
                try {
                    a.expect(ce.labels).toBe(2);
                    a.expect(ce.maxSequence).toBe(cfg.max_position_embeddings);
                    a.expect(ce.closed).toBe(false);

                    const logits = await ce.score([[1, 2, 3], [4, 5, 6, 7]], {
                        batch: 2,
                        tokenTypeIds: [[0, 0, 1], [0, 0, 1, 1]],
                        activation: "none",
                        threads: 1,
                    });
                    const probs = await ce.score([[1, 2, 3], [4, 5, 6, 7]], {
                        batch: 2,
                        tokenTypeIds: [[0, 0, 1], [0, 0, 1, 1]],
                        activation: "sigmoid",
                        threads: 1,
                    });
                    a.expect(ce.workBytes).toBeGreaterThan(0);
                    a.expect(logits).toHaveLength(4);
                    a.expect(probs).toHaveLength(4);
                    for (let i = 0; i < 4; i++) {
                        const expected = 1 / (1 + Math.exp(-logits[i]));
                        a.expect(probs[i]).toBeCloseTo(expected, 5);
                    }

                    await a.rejects(() => ce.score([1, 2], { activation: "softmax" }), RangeError);
                    await a.rejects(() => ce.score([1, 2], { bogus: 1 }), TypeError);
                } finally {
                    ce.close();
                }
                a.expect(ce.closed).toBe(true);

                await a.rejects(() => CrossEncoder.create(st, { ...cfg, num_labels: 3 }), RangeError);
            } finally {
                st.close();
            }
        });
    });
});

// ============================================================================
// Adversarial & prototype integrity
// ============================================================================
m.fn("adversarial", (t) => {
    t.it("survives hostile arguments without crashing", (a) => {
        verify.hostileArgs(a, (arg) => {
            const t0 = new Tensor(arg);
            t0.close();
        });
        verify.hostileArgs(a, (arg) => {
            const t0 = Tensor.from(arg);
            t0.close();
        });
    });

    t.it("preserves built-in prototypes across Tensor operations", (a) => {
        verify.prototypeIntegrity(a, () => {
            const t0 = Tensor.from([1, 2, 3, 4], [2, 2], "f32");
            try {
                t0.toFloat32Array();
                t0.toBytes();
                kernel();
            } finally {
                t0.close();
            }
        });
    });
});

m.run();
