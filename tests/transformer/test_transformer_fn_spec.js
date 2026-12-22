// covers: contract dyna:transformer.* -- function-level spec for Transformer and KVCache
import { Transformer, KVCache } from "dyna:transformer";
import { makeTempDir, readBytes, removeAll, writeFile } from "dyna:file";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:transformer");

let tmpDir = null;
let fileSeq = 0;

function tmpPath(name) {
    return `${tmpDir}/${++fileSeq}_${name}`;
}

function makeTinyStd(extra = {}) {
    return new Transformer({
        vocabSize: 16,
        dim: 8,
        hiddenDim: 16,
        nLayers: 1,
        nHeads: 2,
        nKvHeads: 2,
        maxSeqLen: 16,
        seed: 101,
        ...extra,
    });
}

function makeTinyLooped(extra = {}) {
    return new Transformer({
        vocabSize: 16,
        dim: 8,
        hiddenDim: 16,
        nHeads: 2,
        maxSeqLen: 16,
        looped: true,
        defaultSteps: 3,
        maxSteps: 4,
        hasPrelude: true,
        hasCoda: true,
        inputInject: "gated",
        stepEmbed: true,
        haltMode: "act",
        haltThreshold: 0.99,
        ponderWeight: 0.01,
        kvMode: "per-step",
        seed: 7,
        ...extra,
    });
}

m.beforeAll(() => {
    tmpDir = makeTempDir("trf-fn-spec-");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

m.cls("Transformer", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs standard models with default and full config options deterministically", (a) => {
            const defModel = new Transformer({});
            try {
                a.expect(defModel.closed).toBe(false);
                a.expect(defModel.paramCount).toBeGreaterThan(0);
            } finally {
                defModel.close();
            }

            const cfg = {
                vocabSize: 20,
                dim: 8,
                hiddenDim: 16,
                nLayers: 2,
                nHeads: 4,
                nKvHeads: 2,
                maxSeqLen: 16,
                ropeTheta: 50000.0,
                normEps: 1e-6,
                tieEmbeddings: true,
                seed: 77,
            };
            const m1 = new Transformer(cfg);
            const m2 = new Transformer(cfg);
            const mUntied = new Transformer({ ...cfg, tieEmbeddings: false });
            try {
                a.expect(m1.paramCount).toBe(m2.paramCount);
                a.expect(mUntied.paramCount).toBeGreaterThan(m1.paramCount);
                const f1 = m1.forward([1, 2, 3]);
                const f2 = m2.forward([1, 2, 3]);
                a.expect(f1.logits).toBeAllClose(f2.logits, 1e-6, 1e-6);
            } finally {
                m1.close();
                m2.close();
                mUntied.close();
            }
        });

        t.it("constructs looped variants across all inputInject, haltMode, and kvMode options", (a) => {
            const variants = [
                { inputInject: "none", haltMode: "none", kvMode: "window", windowSize: 4 },
                { inputInject: "add", haltMode: "convergence", haltThreshold: 1e-3, kvMode: "shared" },
                { inputInject: "gated", haltMode: "act", haltThreshold: 0.99, ponderWeight: 0.02, kvMode: "per-step", hasPrelude: true, hasCoda: true, stepEmbed: true },
            ];
            for (const v of variants) {
                const model = makeTinyLooped(v);
                try {
                    const out = model.forward([1, 2], { steps: 3 });
                    a.expect(out.logits).toHaveLength(16);
                    a.expect(out.meanSteps).toBeBetween(1, 3);
                    a.expect(out.ponderLoss).toBeFinite();
                } finally {
                    model.close();
                }
            }
        });

        t.it("rejects call without new, invalid configs, unknown options, and hostile getters", (a) => {
            a.expect(() => Transformer({})).toThrow(TypeError);
            a.expect(() => new Transformer()).toThrow(TypeError);
            verify.rejectsAll(a, (bad) => new Transformer(bad), ["bad", 123, null, true], TypeError);
            a.expect(() => new Transformer({ __bogus: 1 })).toThrow(TypeError);
            a.expect(() => new Transformer({ inputInject: "bogus" })).toThrow(TypeError);
            a.expect(() => new Transformer({ haltMode: "bogus" })).toThrow(TypeError);
            a.expect(() => new Transformer({ kvMode: "bogus" })).toThrow(TypeError);
            a.expect(() => new Transformer({ vocabSize: 0 })).toThrow(RangeError);
            a.expect(() => new Transformer({ dim: 15, nHeads: 4 })).toThrow(RangeError);

            const boom = new Error("trf-hostile-cfg");
            a.expect(() => new Transformer({
                get dim() {
                    throw boom;
                },
            })).toThrow({ type: Error, message: "trf-hostile-cfg" });

            verify.prototypeIntegrity(a, () => {
                const m0 = makeTinyStd();
                m0.close();
            });
        });
    });

    c.fn("closed", (t) => {
        t.it("reflects open and closed lifecycle state", (a) => {
            const model = makeTinyStd();
            a.expect(model.closed).toBe(false);
            model.close();
            a.expect(model.closed).toBe(true);
        });
    });

    c.fn("paramCount", (t) => {
        t.it("returns positive count when open and 0 after close", (a) => {
            const model = makeTinyStd();
            a.expect(model.paramCount).toBeGreaterThan(0);
            model.close();
            a.expect(model.paramCount).toBe(0);
        });
    });

    c.fn("createKVCache", (t) => {
        t.it("creates KVCache with default and explicit maxSeqLen and guards against closed model", (a) => {
            const model = makeTinyStd({ maxSeqLen: 12 });
            try {
                const kvDef = model.createKVCache();
                try {
                    a.expect(kvDef).toBeInstanceOf(KVCache);
                    a.expect(kvDef.maxSeqLen).toBe(12);
                    a.expect(kvDef.length).toBe(0);
                    a.expect(kvDef.closed).toBe(false);
                } finally {
                    kvDef.close();
                }

                const kvCustom = model.createKVCache(8);
                try {
                    a.expect(kvCustom.maxSeqLen).toBe(8);
                } finally {
                    kvCustom.close();
                }

                const model2 = makeTinyStd();
                a.expect(() => model2.createKVCache({
                    valueOf() {
                        model2.close();
                        return 8;
                    },
                })).toThrow(TypeError);
            } finally {
                model.close();
            }
            a.expect(() => model.createKVCache(8)).toThrow(TypeError);
        });
    });

    c.fn("forward", (t) => {
        t.it("runs forward on Uint32Array and number[], supporting fullLogits, kv, and steps", (a) => {
            const model = makeTinyStd();
            try {
                const seqU32 = new Uint32Array([1, 4, 7]);
                const lastOnly = model.forward(seqU32);
                const full = model.forward([1, 4, 7], { fullLogits: true });
                a.expect(lastOnly.logits).toBeInstanceOf(Float32Array);
                a.expect(lastOnly.logits).toHaveLength(16);
                a.expect(full.logits).toHaveLength(48);
                a.expect(lastOnly.logits).toBeAllClose(full.logits.subarray(32, 48), 1e-5, 1e-5);
                a.expect(lastOnly.meanSteps).toBeFinite();
                a.expect(lastOnly.ponderLoss).toBeFinite();

                const kv = model.createKVCache(16);
                try {
                    model.forward([1, 4], { kv });
                    a.expect(kv.length).toBe(2);
                    const inc = model.forward([7], { kv });
                    a.expect(kv.length).toBe(3);
                    a.expect(inc.logits).toBeAllClose(lastOnly.logits, 1e-4, 1e-4);
                } finally {
                    kv.close();
                }
            } finally {
                model.close();
            }

            const looped = makeTinyLooped();
            try {
                const res = looped.forward([1, 2, 3], { steps: 4 });
                a.expect(res.logits).toHaveLength(16);
                a.expect(res.meanSteps).toBeBetween(1, 4);
                a.expect(res.ponderLoss).toBeGreaterThan(0);
            } finally {
                looped.close();
            }
        });

        t.it("rejects bad tokens, unknown options, closed kv/model, and dispose-in-getter", (a) => {
            const model = makeTinyStd();
            try {
                a.expect(() => model.forward()).toThrow(TypeError);
                a.expect(() => model.forward("bad")).toThrow(TypeError);
                a.expect(() => model.forward(new Uint8Array([1, 2]))).toThrow(TypeError);
                a.expect(() => model.forward([])).toThrow(RangeError);
                a.expect(() => model.forward([9999])).toThrow(RangeError);
                a.expect(() => model.forward([1], { __bogus: 1 })).toThrow(TypeError);

                const kvClosed = model.createKVCache(8);
                kvClosed.close();
                a.expect(() => model.forward([1], { kv: kvClosed })).toThrow(TypeError);

                const kvHostile = model.createKVCache(8);
                a.expect(() => model.forward([1], {
                    kv: kvHostile,
                    get steps() {
                        kvHostile.close();
                        return 0;
                    },
                })).toThrow(TypeError);
                a.expect(kvHostile.closed).toBe(false);
                kvHostile.close();

                const mHostile = makeTinyStd();
                a.expect(() => mHostile.forward([1], {
                    get steps() {
                        mHostile.close();
                        return 0;
                    },
                })).toThrow(TypeError);
            } finally {
                model.close();
            }
            a.expect(() => model.forward([1])).toThrow(TypeError);
        });
    });

    c.fn("stepInto", (t) => {
        t.it("writes decode logits into Float32Array and subarray matching forward()", (a) => {
            const model = makeTinyStd();
            const kv = model.createKVCache(16);
            try {
                const ref = model.forward([1, 4, 7, 2]);
                model.forward([1, 4], { kv });
                const backing = new Float32Array(24);
                const view = backing.subarray(4, 20);
                const st1 = model.stepInto(7, kv, view);
                const st2 = model.stepInto(2, kv, view);
                a.expect(kv.length).toBe(4);
                a.expect(st1.meanSteps).toBeFinite();
                a.expect(st2.ponderLoss).toBeFinite();
                a.expect(view).toBeAllClose(ref.logits, 1e-4, 1e-4);
            } finally {
                kv.close();
                model.close();
            }

            const looped = makeTinyLooped();
            const lkv = looped.createKVCache(16);
            try {
                const out = new Float32Array(16);
                const st = looped.stepInto(1, lkv, out, 3);
                a.expect(st.meanSteps).toBeBetween(1, 3);
                a.expect(st.ponderLoss).toBeFinite();
            } finally {
                lkv.close();
                looped.close();
            }
        });

        t.it("rejects missing args, undersized buffer, bad token, closed kv/model, and hostile valueOf", (a) => {
            const model = makeTinyStd();
            const kv = model.createKVCache(8);
            try {
                a.expect(() => model.stepInto(1, kv)).toThrow(TypeError);
                a.expect(() => model.stepInto(1, kv, new Float32Array(4))).toThrow(RangeError);
                a.expect(() => model.stepInto(999, kv, new Float32Array(16))).toThrow(RangeError);

                const kv2 = model.createKVCache(8);
                a.expect(() => model.stepInto(1, kv2, new Float32Array(16), {
                    valueOf() {
                        kv2.close();
                        return 0;
                    },
                })).toThrow(TypeError);

                kv.close();
                a.expect(() => model.stepInto(1, kv, new Float32Array(16))).toThrow(TypeError);
            } finally {
                kv.close();
                model.close();
            }
            a.expect(() => model.stepInto(1, kv, new Float32Array(16))).toThrow(TypeError);
        });
    });

    c.fn("generate", (t) => {
        t.it("supports deterministic sampling options, greedy decoding, eosToken, kv, and steps", (a) => {
            const model = makeTinyStd({ maxSeqLen: 24 });
            try {
                const opts = {
                    temperature: 0.7,
                    topK: 4,
                    topP: 0.9,
                    minP: 0.05,
                    repeatPenalty: 1.1,
                    maxTokens: 5,
                    seed: 999,
                };
                const g1 = model.generate(new Uint32Array([1, 2]), opts);
                const g2 = model.generate([1, 2], opts);
                a.expect(g1.tokens).toBeInstanceOf(Uint32Array);
                a.expect(g1.tokens).toHaveLength(5);
                a.expect(g1.tokens).toEqual(g2.tokens);
                a.expect(g1.meanSteps).toBeFinite();

                const greedyA = model.generate([1, 2], { maxTokens: 4, temperature: 0, seed: 1 });
                const greedyB = model.generate([1, 2], { maxTokens: 4, temperature: 0, seed: 555 });
                a.expect(greedyA.tokens).toEqual(greedyB.tokens);

                const firstTok = greedyA.tokens[0];
                const gEos = model.generate([1, 2], { maxTokens: 5, temperature: 0, eosToken: firstTok });
                a.expect(gEos.tokens.length).toBeLessThanOrEqual(1);

                const kv = model.createKVCache(24);
                try {
                    const gKv = model.generate([1, 2], { maxTokens: 3, temperature: 0.8, seed: 7, kv });
                    a.expect(gKv.tokens).toHaveLength(3);
                    a.expect(kv.length).toBeGreaterThanOrEqual(2);
                } finally {
                    kv.close();
                }
            } finally {
                model.close();
            }

            const looped = makeTinyLooped();
            try {
                const gLoop = looped.generate([1, 2], { maxTokens: 3, temperature: 0, steps: 2, seed: 5 });
                a.expect(gLoop.tokens).toHaveLength(3);
                a.expect(gLoop.meanSteps).toBeGreaterThanOrEqual(1);
            } finally {
                looped.close();
            }
        });

        t.it("rejects bad prompts, maxTokens: 0, unknown options, and closed kv/model", (a) => {
            const model = makeTinyStd();
            const kvClosed = model.createKVCache(8);
            kvClosed.close();
            try {
                const gNull = model.generate([1], null);
                a.expect(gNull.tokens.length).toBeGreaterThan(0);
                a.expect(model.forward([1, 2], null).logits.length).toBeGreaterThan(0);
                a.expect(Number.isFinite(model.trainStep([1, 2], [2, 3], null).loss)).toBe(true);
                a.expect(() => model.generate()).toThrow(TypeError);
                a.expect(() => model.generate("bad")).toThrow(TypeError);
                a.expect(() => model.generate([])).toThrow(RangeError);
                a.expect(() => model.generate([1], { maxTokens: 0 })).toThrow(RangeError);
                a.expect(() => model.generate([1], { __bogus: 1 })).toThrow(TypeError);
                a.expect(() => model.generate([1], { kv: kvClosed })).toThrow(TypeError);
            } finally {
                model.close();
            }
            a.expect(() => model.generate([1])).toThrow(TypeError);
        });
    });

    c.fn("trainStep", (t) => {
        t.it("reduces loss across AdamW and Muon steps with full TrainStepOptions on standard and looped models", (a) => {
            const model = makeTinyStd({ tieEmbeddings: false, seed: 55 });
            try {
                const r0 = model.trainStep(new Uint32Array([1, 2, 3, 4]), new Uint32Array([2, 3, 4, 5]), {
                    lr: 0.05,
                    weightDecay: 0.001,
                    beta1: 0.9,
                    beta2: 0.999,
                    eps: 1e-8,
                    gradClip: 1.0,
                    optimizer: "adamw",
                });
                a.expect(r0.loss).toBeFinite();
                a.expect(r0.ponderLoss).toBeFinite();
                a.expect(r0.gradNorm).toBeGreaterThanOrEqual(0);
                a.expect(r0.meanSteps).toBeFinite();

                let rLast = r0;
                for (let i = 0; i < 10; i++) {
                    rLast = model.trainStep([1, 2, 3, 4], [2, 3, 4, 5], {
                        lr: 0.05,
                        optimizer: "muon",
                    });
                }
                a.expect(rLast.loss).toBeLessThan(r0.loss);
            } finally {
                model.close();
            }

            const looped = makeTinyLooped();
            try {
                const tr = looped.trainStep([1, 2, 3], [2, 3, 4], {
                    lr: 0.01,
                    weightDecay: 0.001,
                    beta1: 0.85,
                    beta2: 0.99,
                    eps: 1e-7,
                    gradClip: 0.5,
                    steps: 3,
                    bpttSteps: 2,
                    optimizer: "adamw",
                });
                a.expect(tr.loss).toBeFinite();
                a.expect(tr.loss).toBeGreaterThan(0);
                a.expect(tr.gradNorm).toBeGreaterThanOrEqual(0);
            } finally {
                looped.close();
            }
        });

        t.it("rejects missing args, length mismatch, unknown optimizer/options, and closed model", (a) => {
            const model = makeTinyStd();
            try {
                a.expect(() => model.trainStep([1])).toThrow(TypeError);
                a.expect(() => model.trainStep([1, 2], [1])).toThrow(RangeError);
                a.expect(() => model.trainStep([1], [2], { optimizer: "sgd" })).toThrow(TypeError);
                a.expect(() => model.trainStep([1], [2], { __bogus: 1 })).toThrow(TypeError);
            } finally {
                model.close();
            }
            a.expect(() => model.trainStep([1], [2])).toThrow(TypeError);
        });
    });

    c.fn("tensor", (t) => {
        t.it("returns defensive Float32Array copies for existing tensors and null for unknown names", (a) => {
            const model = makeTinyLooped();
            try {
                const tokEmb = model.tensor("tok_emb");
                a.expect(tokEmb).toBeInstanceOf(Float32Array);
                const orig = tokEmb[0];
                tokEmb[0] = 123456.0;
                const tokEmb2 = model.tensor("tok_emb");
                a.expect(tokEmb2[0]).toBe(orig);

                a.expect(model.tensor("loop.wq")).toBeInstanceOf(Float32Array);
                a.expect(model.tensor("step_emb")).toBeInstanceOf(Float32Array);
                a.expect(model.tensor("nonexistent_tensor_xyz")).toBeNull();
                a.expect(() => model.tensor()).toThrow(TypeError);
            } finally {
                model.close();
            }
            a.expect(() => model.tensor("tok_emb")).toThrow(TypeError);
        });
    });

    c.fn("save", (t) => {
        t.it("saves standard and looped checkpoints and rejects missing args, bad paths, or closed model", (a) => {
            const model = makeTinyStd();
            const p = tmpPath("save_std.trf");
            try {
                model.save(p);
                const raw = readBytes(p);
                a.expect(raw.byteLength).toBeGreaterThan(0);
                a.expect(() => model.save()).toThrow(TypeError);
                a.expect(() => model.save(`${tmpDir}/no-such-subdir/out.trf`)).toThrow(TypeError);
            } finally {
                model.close();
            }
            a.expect(() => model.save(p)).toThrow(TypeError);
        });
    });

    c.fn("load", (t) => {
        t.it("loads saved standard and looped checkpoints with matching logits and paramCount", (a) => {
            for (const [label, factory, fwdOpts] of [
                ["std", () => makeTinyStd(), undefined],
                ["looped", () => makeTinyLooped(), { steps: 3 }],
            ]) {
                const model = factory();
                const ckpt = tmpPath(`ckpt_${label}.trf`);
                let loaded = null;
                try {
                    model.save(ckpt);
                    loaded = Transformer.load(ckpt);
                    a.expect(loaded).toBeInstanceOf(Transformer);
                    a.expect(loaded.paramCount).toBe(model.paramCount);
                    const f1 = model.forward([1, 2, 3], fwdOpts);
                    const f2 = loaded.forward([1, 2, 3], fwdOpts);
                    a.expect(f2.logits).toBeAllClose(f1.logits, 1e-6, 1e-6);
                } finally {
                    if (loaded) loaded.close();
                    model.close();
                }
            }
        });

        t.it("rejects missing, empty, garbage, and truncated checkpoint files", (a) => {
            a.expect(() => Transformer.load()).toThrow(TypeError);

            const emptyPath = tmpPath("empty.trf");
            writeFile(emptyPath, "");

            const garbagePath = tmpPath("garbage.trf");
            writeFile(garbagePath, new Uint8Array([0xde, 0xad, 0xbe, 0xef, 1, 2, 3, 4]));

            const validPath = tmpPath("valid_src.trf");
            const model = makeTinyStd();
            try {
                model.save(validPath);
            } finally {
                model.close();
            }
            const validBytes = readBytes(validPath);
            const truncPath = tmpPath("trunc.trf");
            writeFile(truncPath, validBytes.subarray(0, Math.floor(validBytes.length / 2)));

            const badPaths = [
                `${tmpDir}/does_not_exist.trf`,
                emptyPath,
                garbagePath,
                truncPath,
            ];
            verify.rejectsAll(a, (p) => Transformer.load(p), badPaths, TypeError);
        });
    });

    c.fn("close", (t) => {
        t.it("is idempotent and blocks subsequent operations", (a) => {
            const model = makeTinyStd();
            model.close();
            model.close();
            a.expect(model.closed).toBe(true);
            a.expect(model.paramCount).toBe(0);
            a.expect(() => model.forward([1])).toThrow(TypeError);
        });
    });

    c.fn("dispose", (t) => {
        t.it("is idempotent and releases model resources identically to close()", (a) => {
            const model = makeTinyStd();
            model.dispose();
            model.dispose();
            a.expect(model.closed).toBe(true);
            a.expect(model.paramCount).toBe(0);
            a.expect(() => model.generate([1])).toThrow(TypeError);
        });
    });
});

m.cls("KVCache", (c) => {
    c.fn("constructor", (t) => {
        t.it("rejects direct construction with or without new", (a) => {
            a.expect(() => new KVCache()).toThrow(TypeError);
            a.expect(() => KVCache()).toThrow(TypeError);
        });
    });

    c.fn("length", (t) => {
        t.it("tracks cached token count across forward, stepInto, truncate, reset, and close", (a) => {
            const model = makeTinyStd();
            const kv = model.createKVCache(16);
            try {
                a.expect(kv.length).toBe(0);
                model.forward([1, 2, 3], { kv });
                a.expect(kv.length).toBe(3);
                model.stepInto(4, kv, new Float32Array(16));
                a.expect(kv.length).toBe(4);
                kv.truncate(2);
                a.expect(kv.length).toBe(2);
                kv.reset();
                a.expect(kv.length).toBe(0);
            } finally {
                kv.close();
                model.close();
            }
            a.expect(kv.length).toBe(0);
        });
    });

    c.fn("maxSeqLen", (t) => {
        t.it("reports configured capacity while open and 0 after close", (a) => {
            const model = makeTinyStd();
            const kv = model.createKVCache(10);
            try {
                a.expect(kv.maxSeqLen).toBe(10);
            } finally {
                kv.close();
                model.close();
            }
            a.expect(kv.maxSeqLen).toBe(0);
        });
    });

    c.fn("closed", (t) => {
        t.it("transitions from false to true on close or dispose", (a) => {
            const model = makeTinyStd();
            const kv = model.createKVCache(8);
            try {
                a.expect(kv.closed).toBe(false);
                kv.close();
                a.expect(kv.closed).toBe(true);
            } finally {
                model.close();
            }
        });
    });

    c.fn("truncate", (t) => {
        t.it("rolls back cache in O(1) so re-stepping reproduces exact logits, and rejects bad lengths", (a) => {
            const model = makeTinyStd();
            const kv = model.createKVCache(16);
            try {
                const ref = model.forward([1, 4, 7, 2]);
                model.forward([1, 4], { kv });
                const out = new Float32Array(16);
                model.stepInto(7, kv, out);
                model.stepInto(2, kv, out);
                a.expect(out).toBeAllClose(ref.logits, 1e-4, 1e-4);

                kv.truncate(2);
                a.expect(kv.length).toBe(2);
                model.stepInto(7, kv, out);
                model.stepInto(2, kv, out);
                a.expect(out).toBeAllClose(ref.logits, 1e-4, 1e-4);

                a.expect(() => kv.truncate()).toThrow(TypeError);
                a.expect(() => kv.truncate(99)).toThrow(RangeError);

                const kvHostile = model.createKVCache(8);
                a.expect(() => kvHostile.truncate({
                    valueOf() {
                        kvHostile.close();
                        return 0;
                    },
                })).toThrow(TypeError);
            } finally {
                kv.close();
                model.close();
            }
            a.expect(() => kv.truncate(0)).toThrow(TypeError);
        });
    });

    c.fn("reset", (t) => {
        t.it("clears length to 0 for clean reuse and throws after close", (a) => {
            const model = makeTinyStd();
            const kv = model.createKVCache(16);
            try {
                const first = model.forward([1, 2, 3], { kv });
                a.expect(kv.length).toBe(3);
                kv.reset();
                a.expect(kv.length).toBe(0);
                const second = model.forward([1, 2, 3], { kv });
                a.expect(kv.length).toBe(3);
                a.expect(second.logits).toBeAllClose(first.logits, 1e-6, 1e-6);
            } finally {
                kv.close();
                model.close();
            }
            a.expect(() => kv.reset()).toThrow(TypeError);
        });
    });

    c.fn("close", (t) => {
        t.it("is idempotent and invalidates truncate and reset", (a) => {
            const model = makeTinyStd();
            const kv = model.createKVCache(8);
            try {
                kv.close();
                kv.close();
                a.expect(kv.closed).toBe(true);
                a.expect(() => kv.truncate(0)).toThrow(TypeError);
                a.expect(() => kv.reset()).toThrow(TypeError);
            } finally {
                model.close();
            }
        });
    });

    c.fn("dispose", (t) => {
        t.it("is idempotent and releases cache identically to close()", (a) => {
            const model = makeTinyStd();
            const kv = model.createKVCache(8);
            try {
                kv.dispose();
                kv.dispose();
                a.expect(kv.closed).toBe(true);
                a.expect(kv.length).toBe(0);
                a.expect(kv.maxSeqLen).toBe(0);
                a.expect(() => kv.reset()).toThrow(TypeError);
            } finally {
                model.close();
            }
        });
    });
});

function buildSafetensors(entries) {
    const hdr = {};
    let offset = 0;
    const chunks = [];
    for (const [name, dtype, shape, bytes] of entries) {
        const end = offset + bytes.byteLength;
        hdr[name] = { dtype, shape, data_offsets: [offset, end] };
        chunks.push(bytes);
        offset = end;
    }
    const jsonBytes = new TextEncoder().encode(JSON.stringify(hdr));
    const total = new Uint8Array(8 + jsonBytes.byteLength + offset);
    const dv = new DataView(total.buffer);
    dv.setUint32(0, jsonBytes.byteLength, true);
    dv.setUint32(4, 0, true);
    total.set(jsonBytes, 8);
    let pos = 8 + jsonBytes.byteLength;
    for (const c of chunks) {
        total.set(c, pos);
        pos += c.byteLength;
    }
    return total;
}

function f32ToF16Bits(val) {
    const f32 = new Float32Array([val]);
    const u32 = new Uint32Array(f32.buffer)[0];
    const sign = (u32 >>> 16) & 0x8000;
    const exp = ((u32 >>> 23) & 0xff) - 127 + 15;
    const mant = u32 & 0x7fffff;
    if (exp <= 0) return sign;
    if (exp >= 31) return sign | 0x7c00 | (mant ? 0x0200 : 0);
    return sign | (exp << 10) | (mant >>> 13);
}

function f32ToBf16Bits(val) {
    const f32 = new Float32Array([val]);
    const u32 = new Uint32Array(f32.buffer)[0];
    return u32 >>> 16;
}

function modelParamNames(model, cfg) {
    const names = [["tok_emb", [cfg.vocabSize, cfg.dim]], ["norm_f", [cfg.dim]]];
    if (cfg.tieEmbeddings === false) names.push(["lm_head", [cfg.vocabSize, cfg.dim]]);
    for (let l = 0; l < cfg.nLayers; l++) {
        const p = `layers.${l}`;
        const kvDim = (cfg.nKvHeads || cfg.nHeads) * (cfg.dim / cfg.nHeads);
        names.push(
            [`${p}.norm1`, [cfg.dim]],
            [`${p}.wq`, [cfg.dim, cfg.dim]],
            [`${p}.wk`, [kvDim, cfg.dim]],
            [`${p}.wv`, [kvDim, cfg.dim]],
            [`${p}.wo`, [cfg.dim, cfg.dim]],
            [`${p}.norm2`, [cfg.dim]],
            [`${p}.w1`, [cfg.hiddenDim, cfg.dim]],
            [`${p}.w3`, [cfg.hiddenDim, cfg.dim]],
            [`${p}.w2`, [cfg.dim, cfg.hiddenDim]],
        );
    }
    return names;
}

function modelToSafetensors(model, cfg, dtype = "F32", extra = [], mutate = null) {
    const entries = [];
    for (const [name, shape] of modelParamNames(model, cfg)) {
        const t = model.tensor(name);
        if (mutate) mutate(name, t);
        let bytes;
        if (dtype === "F32") {
            bytes = new Uint8Array(t.buffer.slice(0));
        } else if (dtype === "F16") {
            const u16 = new Uint16Array(t.length);
            for (let i = 0; i < t.length; i++) u16[i] = f32ToF16Bits(t[i]);
            bytes = new Uint8Array(u16.buffer);
        } else {
            const u16 = new Uint16Array(t.length);
            for (let i = 0; i < t.length; i++) u16[i] = f32ToBf16Bits(t[i]);
            bytes = new Uint8Array(u16.buffer);
        }
        entries.push([name, dtype, shape, bytes]);
    }
    for (const e of extra) entries.push(e);
    return buildSafetensors(entries);
}

m.cls("HardeningAndSafetensors", (c) => {
    c.fn("securityAndBounds", (t) => {
        t.it("rejects defaultSteps > maxSteps, uint32 wrap, bad enums, non-finite floats, and NUL bytes", (a) => {
            a.expect(() => new Transformer({ looped: true, maxSteps: 1, defaultSteps: 0xffffffff, hasPrelude: true, hasCoda: true })).toThrow(RangeError);
            a.expect(() => new Transformer({ looped: true, maxSteps: 2, defaultSteps: 4 })).toThrow(RangeError);
            a.expect(() => new Transformer({ ropeTheta: NaN })).toThrow(RangeError);
            a.expect(() => new Transformer({ normEps: -1 })).toThrow(RangeError);
            a.expect(() => new Transformer({ ponderWeight: -0.1 })).toThrow(RangeError);
            a.expect(() => new Transformer({ haltThreshold: NaN })).toThrow(RangeError);
            a.expect(() => new Transformer({ maxSeqLen: 8, windowSize: 16 })).toThrow(RangeError);
            a.expect(() => new Transformer({ inputInject: "add\0bad" })).toThrow(TypeError);
            a.expect(() => new Transformer({ haltMode: "act\0bad" })).toThrow(TypeError);
            a.expect(() => new Transformer({ kvMode: "shared\0bad" })).toThrow(TypeError);
            a.expect(() => new Transformer([])).toThrow(TypeError);
            a.expect(() => new Transformer(() => {})).toThrow(TypeError);
            a.expect(() => new Transformer({ ropeTheta: 0.5 })).toThrow(RangeError);
        });

        t.it("rejects cross-model KVCache, bad typed arrays, immutable stepInto target, SAB, and out-of-range targets", (a) => {
            const m1 = makeTinyStd({ nKvHeads: 2 });
            const m2 = makeTinyStd({ nKvHeads: 1 });
            const m3 = makeTinyStd({ nLayers: 2 });
            const m4 = makeTinyLooped();
            const kv2 = m2.createKVCache(8);
            const kv3 = m3.createKVCache(8);
            const kv4 = m4.createKVCache(8);
            const kv1 = m1.createKVCache(8);
            try {
                a.expect(() => m1.forward([1], { kv: kv2 })).toThrow(RangeError);
                a.expect(() => m3.forward([1], { kv: kv1 })).toThrow(RangeError);
                a.expect(() => m1.forward([1], { kv: kv4 })).toThrow(RangeError);
                a.expect(() => m1.stepInto(1, kv2, new Float32Array(16))).toThrow(RangeError);
                a.expect(() => m1.generate([1], { kv: kv2, maxTokens: 2 })).toThrow(RangeError);

                a.expect(() => m1.forward(new Float32Array([1, 2]))).toThrow(TypeError);
                a.expect(() => m1.forward(new Int32Array([1, 2]))).toThrow(TypeError);
                a.expect(() => m1.stepInto(1, kv1, new Int32Array(16))).toThrow(TypeError);
                a.expect(() => m1.stepInto(1, kv1, new Uint32Array(16))).toThrow(TypeError);
                const immF32 = new Float32Array(new ArrayBuffer(16 * 4).transferToImmutable());
                a.expect(() => m1.stepInto(1, kv1, immF32)).toThrow(TypeError);
                const sab = new SharedArrayBuffer(16 * 4);
                a.expect(() => m1.stepInto(1, kv1, new Float32Array(sab))).toThrow(TypeError);
                a.expect(() => m1.forward(new Uint32Array(sab, 0, 2))).toThrow(TypeError);

                a.expect(() => m1.trainStep([1, 2], [1, 999])).toThrow(RangeError);
                a.expect(() => m1.trainStep([1], [1], { optimizer: "adamw\0x" })).toThrow(TypeError);
                a.expect(() => m1.trainStep([1], [1], { beta1: 1 })).toThrow(RangeError);
                a.expect(() => m1.trainStep([1], [1], { beta2: 1 })).toThrow(RangeError);
                a.expect(() => m1.trainStep([1], [1], { beta1: 1.1 })).toThrow(RangeError);
                a.expect(() => m1.trainStep([1], [1], { beta2: -0.1 })).toThrow(RangeError);
                a.expect(() => m1.trainStep([1], [1], { lr: NaN })).toThrow(RangeError);
                a.expect(() => m1.trainStep([1], [1], { weightDecay: -1 })).toThrow(RangeError);
                a.expect(() => m1.tensor("tok_emb\0x")).toThrow(TypeError);
                a.expect(() => m1.save(`${tmpDir}/bad\0.trf`)).toThrow(TypeError);
                a.expect(() => Transformer.load(`${tmpDir}/bad\0.trf`)).toThrow(TypeError);
                a.expect(() => m1.generate([1], { eosToken: null })).toThrow(TypeError);

                const origF32 = globalThis.Float32Array;
                globalThis.Float32Array = function () {
                    throw new Error("tampered-ctor");
                };
                try {
                    const out = m1.forward([1]);
                    a.expect(out.logits).toBeInstanceOf(origF32);
                } finally {
                    globalThis.Float32Array = origF32;
                }
            } finally {
                kv1.close(); kv2.close(); kv3.close(); kv4.close();
                m1.close(); m2.close(); m3.close(); m4.close();
            }
        });

        t.it("detects corrupted header cfg, trailing bytes, and supports Symbol.dispose / Symbol.asyncDispose", async (a) => {
            const m0 = makeTinyStd();
            const ckpt = tmpPath("hardened.trf");
            try {
                m0.save(ckpt);
            } finally {
                m0.close();
            }
            const raw = readBytes(ckpt);
            const hdrCorrupt = Uint8Array.from(raw);
            hdrCorrupt[40] ^= 0xff;
            const hdrPath = tmpPath("hdr_corrupt.trf");
            writeFile(hdrPath, hdrCorrupt);
            a.expect(() => Transformer.load(hdrPath)).toThrow(TypeError);

            const trailing = new Uint8Array(raw.length + 1);
            trailing.set(raw);
            trailing[raw.length] = 0x42;
            const trailPath = tmpPath("trailing.trf");
            writeFile(trailPath, trailing);
            a.expect(() => Transformer.load(trailPath)).toThrow(TypeError);

            const oldVer = Uint8Array.from(raw);
            new DataView(oldVer.buffer).setUint32(4, 1, true);
            const oldPath = tmpPath("oldver.trf");
            writeFile(oldPath, oldVer);
            a.expect(() => Transformer.load(oldPath)).toThrow(TypeError);

            let mRef, kvRef;
            {
                using mDisp = makeTinyStd();
                mRef = mDisp;
                using kvDisp = mDisp.createKVCache(8);
                kvRef = kvDisp;
                a.expect(mDisp.closed).toBe(false);
                a.expect(kvDisp.closed).toBe(false);
            }
            a.expect(kvRef.closed).toBe(true);
            a.expect(mRef.closed).toBe(true);

            const tinyHuge = new Uint8Array(raw.length);
            const tdv = new DataView(tinyHuge.buffer);
            tdv.setUint32(0, 0x54524631, true);
            tdv.setUint32(4, 2, true);
            tdv.setUint32(8, 262144, true);
            tdv.setUint32(12, 8192, true);
            tdv.setUint32(16, 16384, true);
            tdv.setUint32(20, 128, true);
            const hugePath = tmpPath("tiny_huge.trf");
            writeFile(hugePath, tinyHuge);
            a.expect(() => Transformer.load(hugePath)).toThrow(TypeError);

            let mAsyncRef;
            {
                await using mA = makeTinyStd();
                mAsyncRef = mA;
                a.expect(mA.closed).toBe(false);
            }
            a.expect(mAsyncRef.closed).toBe(true);
        });
    });

    c.fn("fromSafetensors", (t) => {
        t.it("loads F32, F16, and BF16 weights from buffer and file path with matching logits", (a) => {
            const cfg = { vocabSize: 16, dim: 8, hiddenDim: 16, nLayers: 1, nHeads: 2, nKvHeads: 2, maxSeqLen: 16, tieEmbeddings: true, seed: 33 };
            const src = new Transformer(cfg);
            try {
                const refLogits = src.forward([1, 2, 3]).logits;
                for (const [dtype, tol] of [["F32", 1e-6], ["F16", 1e-2], ["BF16", 5e-2]]) {
                    const stBytes = modelToSafetensors(src, cfg, dtype);
                    const loaded = Transformer.fromSafetensors(cfg, stBytes);
                    try {
                        a.expect(loaded.forward([1, 2, 3]).logits).toBeAllClose(refLogits, tol, tol);
                    } finally {
                        loaded.close();
                    }
                    if (dtype === "F32") {
                        const p = tmpPath("model.safetensors");
                        writeFile(p, stBytes);
                        const fromFile = Transformer.fromSafetensors(cfg, p);
                        try {
                            a.expect(fromFile.forward([1, 2, 3]).logits).toBeAllClose(refLogits, tol, tol);
                        } finally {
                            fromFile.close();
                        }
                    }
                }
            } finally {
                src.close();
            }
        });

        t.it("enforces strict, rejectExtra, shape, dtype, non-finite checks, and atomicity on loadSafetensors", (a) => {
            const cfg = { vocabSize: 16, dim: 8, hiddenDim: 16, nLayers: 1, nHeads: 2, nKvHeads: 2, maxSeqLen: 16, tieEmbeddings: true, seed: 44 };
            const src = new Transformer(cfg);
            const dst = new Transformer({ ...cfg, seed: 99 });
            try {
                const origTok = dst.tensor("tok_emb");
                const extraBytes = new Uint8Array(4 * 4);
                const withExtra = modelToSafetensors(src, cfg, "F32", [["lm_head", "F32", [4], extraBytes]]);
                a.expect(() => Transformer.fromSafetensors(cfg, withExtra)).toThrow(TypeError);
                const okExtra = Transformer.fromSafetensors(cfg, withExtra, { rejectExtra: false });
                okExtra.close();

                const names = modelParamNames(src, cfg);
                const lastParam = names[names.length - 1][0];
                const withNaN = modelToSafetensors(src, cfg, "F32", [], (nm, arr) => {
                    if (nm === lastParam) arr[arr.length - 1] = NaN;
                });
                a.expect(() => dst.loadSafetensors(withNaN)).toThrow(TypeError);
                a.expect(dst.tensor("tok_emb")).toEqual(origTok);
                const withInfF16 = modelToSafetensors(src, cfg, "F16", [], (nm, arr) => {
                    if (nm === lastParam) arr[0] = Infinity;
                });
                a.expect(() => dst.loadSafetensors(withInfF16)).toThrow(TypeError);
                const padded = new Uint8Array(withNaN.length + 1);
                padded.set(withNaN, 1);
                const okNonFin = dst.loadSafetensors(padded.subarray(1), { rejectNonFinite: false });
                a.expect(okNonFin).toBe(names.length);

                const missingOne = buildSafetensors([
                    ["norm_f", "F32", [8], new Uint8Array(8 * 4)],
                ]);
                a.expect(() => Transformer.fromSafetensors(cfg, missingOne)).toThrow(TypeError);
                const partial = dst.loadSafetensors(missingOne, { strict: false });
                a.expect(partial).toBe(1);

                const validSt = modelToSafetensors(src, cfg, "F32");
                const badShapeSt = buildSafetensors([
                    ["tok_emb", "F32", [16 * 8], new Uint8Array(16 * 8 * 4)],
                ]);
                a.expect(() => dst.loadSafetensors(badShapeSt, { strict: false, rejectExtra: false })).toThrow(TypeError);
                const badDtypeSt = buildSafetensors([
                    ["norm_f", "I32", [8], new Uint8Array(8 * 4)],
                ]);
                a.expect(() => dst.loadSafetensors(badDtypeSt, { strict: false, rejectExtra: false })).toThrow(TypeError);

                const n = dst.loadSafetensors(validSt);
                a.expect(n).toBe(names.length);

                const validF16 = modelToSafetensors(src, cfg, "F16");
                const pad16 = new Uint8Array(validF16.length + 1);
                pad16.set(validF16, 1);
                a.expect(dst.loadSafetensors(pad16.subarray(1))).toBe(names.length);
            } finally {
                dst.close();
                src.close();
            }
        });
    });
});

m.run();
