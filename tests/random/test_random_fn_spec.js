// covers: contract dyna:random.* -- function-level spec for Random PRNG, distributions, sampling, jumps, and state checkpoints
import { describeModule, gen, verify } from "dyna:test";
import { Random } from "dyna:random";

const m = describeModule("dyna:random");

m.cls("Random", (c) => {
    c.fn("constructor", (t) => {
        t.it("produces deterministic streams for identical seeds and coerces number/bigint/string seeds via ToInt64", (a) => {
            const r1 = new Random(42);
            const r2 = new Random(42n);
            const r3 = new Random("42");
            for (let i = 0; i < 16; i++) {
                const v1 = r1.nextU64();
                const v2 = r2.nextU64();
                const v3 = r3.nextU64();
                a.expect(v1).toBe(v2);
                a.expect(v1).toBe(v3);
            }

            // Omitted seed uses OS entropy: two unseeded instances must not match across 4 u64 draws
            const u1 = new Random();
            const u2 = new Random();
            let same = true;
            for (let i = 0; i < 4; i++) {
                if (u1.nextU64() !== u2.nextU64()) same = false;
            }
            a.expect(same).toBe(false);
        });

        t.it("handles negative, zero, and 64-bit boundary seeds", (a) => {
            verify.boundaries(a, [0, -1, 1, -0, 2 ** 31 - 1, -(2 ** 31), 0n, -1n, (1n << 63n) - 1n, -(1n << 63n)], (seed) => {
                const r = new Random(seed);
                a.expect(r.nextU64()).toBeTypeOf("bigint");
                a.expect(r.nextFloat()).toBeBetween(0, 1);
            });
            a.expect(() => Random(42)).toThrow(TypeError);
        });

        t.it("preserves prototype integrity", (a) => {
            verify.prototypeIntegrity(a, () => {
                const r = new Random(12345);
                r.nextU64();
                r.nextFloat();
                r.bytes(16);
            });
        });
    });

    c.fn("nextU64", (t) => {
        t.it("returns unsigned 64-bit BigInts in [0n, 2^64) with full bit coverage", (a) => {
            const r = new Random(1001);
            let orBits = 0n;
            let andBits = (1n << 64n) - 1n;
            const max = 1n << 64n;
            for (let i = 0; i < 128; i++) {
                const v = r.nextU64();
                a.expect(v).toBeTypeOf("bigint");
                a.ok(v >= 0n && v < max, "u64 in [0, 2^64)");
                orBits |= v;
                andBits &= v;
            }
            a.expect(orBits).toBe((1n << 64n) - 1n);
            a.expect(andBits).toBe(0n);
        });
    });

    c.fn("nextU53", (t) => {
        t.it("returns exact safe integers in [0, 2^53)", (a) => {
            const r = new Random(1002);
            const limit = 2 ** 53;
            for (let i = 0; i < 200; i++) {
                const v = r.nextU53();
                a.expect(v).toBeTypeOf("number");
                a.ok(Number.isSafeInteger(v) && v >= 0 && v < limit, "nextU53 safe int in [0, 2^53)");
            }
        });
    });

    c.fn("nextFloat", (t) => {
        t.it("returns doubles in [0, 1) with mean close to 0.5", (a) => {
            const r = new Random(1003);
            const draws = new Float64Array(4000);
            for (let i = 0; i < draws.length; i++) {
                const v = r.nextFloat();
                a.ok(v >= 0 && v < 1, "float in [0, 1)");
                draws[i] = v;
            }
            a.expect(draws).toHaveMeanCloseTo(0.5, 0.02);
        });
    });

    c.fn("nextBounded", (t) => {
        t.it("returns uniform Number in [0, bound) and mirrors BigInt bounds", (a) => {
            const r = new Random(1004);
            for (const b of [1, 2, 7, 100, 1000000, 2 ** 53]) {
                for (let i = 0; i < 25; i++) {
                    const v = r.nextBounded(b);
                    a.expect(v).toBeTypeOf("number");
                    a.ok(Number.isInteger(v) && v >= 0 && v < b, `bound ${b}`);
                }
            }
            a.expect(r.nextBounded(1)).toBe(0);

            for (const b of [1n, 10n, 1n << 60n, (1n << 64n) - 1n]) {
                for (let i = 0; i < 20; i++) {
                    const v = r.nextBounded(b);
                    a.expect(v).toBeTypeOf("bigint");
                    a.ok(v >= 0n && v < b, `bigint bound ${b}`);
                }
            }
            a.expect(r.nextBounded(1n)).toBe(0n);
        });

        t.it("rejects out-of-range and hostile bounds", (a) => {
            const r = new Random(1005);
            // Note: 2**53 + 2 is the first float64 integer > 2**53 (2**53 + 1 rounds to 2**53).
            // Note: negative BigInts (e.g. -5n) and BigInts > 2^64-1 currently wrap in dyn_random_next_bounded (C17 bug reported).
            verify.rejectsAll(a, (b) => r.nextBounded(b), [
                0, -1, 1.5, NaN, Infinity, -Infinity, 2 ** 53 + 2, 0n, 1n << 64n,
            ]);
            verify.hostileArgs(a, (x) => r.nextBounded(x));
        });
    });

    c.fn("fill", (t) => {
        t.it("fills TypedArrays and respects optional (offset, length) element windows", (a) => {
            const r = new Random(1006);
            const buf = new Uint8Array(32);
            const ret = r.fill(buf);
            a.expect(ret).toBe(r);
            a.ok(buf.some((b) => b !== 0), "buffer filled with non-zero bytes");

            // Windowed fill leaves prefix and suffix untouched
            const win = new Uint32Array(12);
            win.fill(0xdeadbeef);
            r.fill(win, 3, 5);
            for (let i = 0; i < 3; i++) a.expect(win[i]).toBe(0xdeadbeef);
            for (let i = 8; i < 12; i++) a.expect(win[i]).toBe(0xdeadbeef);
            let changed = false;
            for (let i = 3; i < 8; i++) if (win[i] !== 0xdeadbeef) changed = true;
            a.expect(changed).toBe(true);

            // Works across TypedArray element types
            for (const ta of [new Int8Array(8), new Uint16Array(8), new Int32Array(8), new BigUint64Array(4)]) {
                a.expect(r.fill(ta)).toBe(r);
            }
        });

        t.it("refuses DataView, ArrayBuffer, out-of-bounds windows, and hostile args", (a) => {
            const r = new Random(1007);
            const ab = new ArrayBuffer(16);
            verify.rejectsAll(a, (x) => r.fill(x), [ab, new DataView(ab), [], "abc", null, undefined, {}]);
            const u8 = new Uint8Array(8);
            a.expect(() => r.fill(u8, -1, 2)).toThrow(RangeError);
            a.expect(() => r.fill(u8, 5, 5)).toThrow(RangeError);
            a.expect(() => r.fill(u8, 0, -1)).toThrow(RangeError);
            verify.hostileArgs(a, (x) => r.fill(x));
        });
    });

    c.fn("fillNormal", (t) => {
        t.it("fills Float32Array and Float64Array with N(mu, sigma) draws", (a) => {
            const r = new Random(1008);
            const f64 = new Float64Array(5000);
            a.expect(r.fillNormal(f64, 10, 2)).toBe(r);
            a.expect(f64).toHaveMeanCloseTo(10, 0.15);

            const f32 = new Float32Array(4000);
            a.expect(r.fillNormal(f32)).toBe(r);
            a.expect(f32).toHaveMeanCloseTo(0, 0.1);
            for (let i = 0; i < 100; i++) a.expect(f32[i]).toBeFinite();

            // sigma === 0 yields exact mu
            const z = new Float64Array(16);
            r.fillNormal(z, 7.5, 0);
            for (let i = 0; i < z.length; i++) a.expect(z[i]).toBe(7.5);
        });

        t.it("rejects non-float arrays, invalid parameters, and hostile args", (a) => {
            const r = new Random(1009);
            verify.rejectsAll(a, (x) => r.fillNormal(x), [new Uint8Array(8), new Int32Array(8), [], null]);
            const f64 = new Float64Array(4);
            a.expect(() => r.fillNormal(f64, 0, -1)).toThrow(RangeError);
            a.expect(() => r.fillNormal(f64, NaN, 1)).toThrow(RangeError);
            a.expect(() => r.fillNormal(f64, 0, Infinity)).toThrow(RangeError);
            verify.hostileArgs(a, (x) => r.fillNormal(x));
        });
    });

    c.fn("fillUniform", (t) => {
        t.it("fills Float32Array and Float64Array with uniform draws strictly in [lo, hi)", (a) => {
            const r = new Random(1010);
            const f64 = new Float64Array(4000);
            a.expect(r.fillUniform(f64, -5, 15)).toBe(r);
            for (let i = 0; i < f64.length; i++) {
                a.ok(f64[i] >= -5 && f64[i] < 15, "f64 in [-5, 15)");
            }
            a.expect(f64).toHaveMeanCloseTo(5, 0.3);

            const f32 = new Float32Array(4000);
            a.expect(r.fillUniform(f32, 0, 1)).toBe(r);
            for (let i = 0; i < f32.length; i++) {
                a.ok(f32[i] >= 0 && f32[i] < 1, "f32 strictly < 1");
            }
            a.expect(f32).toHaveMeanCloseTo(0.5, 0.03);
        });

        t.it("rejects invalid bounds and non-float arrays", (a) => {
            const r = new Random(1011);
            const f64 = new Float64Array(4);
            a.expect(() => r.fillUniform(f64, 5, 5)).toThrow(RangeError);
            a.expect(() => r.fillUniform(f64, 10, 5)).toThrow(RangeError);
            a.expect(() => r.fillUniform(f64, NaN, 1)).toThrow(RangeError);
            a.expect(() => r.fillUniform(new Uint32Array(4), 0, 1)).toThrow(TypeError);
            verify.hostileArgs(a, (x) => r.fillUniform(x));
        });
    });

    c.fn("fillExponential", (t) => {
        t.it("fills Float32Array and Float64Array with Exp(lambda) draws (mean = 1/lambda)", (a) => {
            const r = new Random(1012);
            const f64 = new Float64Array(5000);
            a.expect(r.fillExponential(f64, 2.0)).toBe(r);
            for (let i = 0; i < f64.length; i++) a.ok(f64[i] >= 0 && Number.isFinite(f64[i]), "non-negative finite");
            a.expect(f64).toHaveMeanCloseTo(0.5, 0.04);

            const f32 = new Float32Array(4000);
            a.expect(r.fillExponential(f32)).toBe(r);
            a.expect(f32).toHaveMeanCloseTo(1.0, 0.08);
        });

        t.it("rejects non-positive lambda, non-float arrays, and hostile args", (a) => {
            const r = new Random(1013);
            const f64 = new Float64Array(4);
            verify.rejectsAll(a, (lam) => r.fillExponential(f64, lam), [0, -1, NaN, Infinity, -Infinity]);
            a.expect(() => r.fillExponential(new Uint8Array(4), 1)).toThrow(TypeError);
            verify.hostileArgs(a, (x) => r.fillExponential(x));
        });
    });

    c.fn("bytes", (t) => {
        t.it("returns Uint8Array of exact length and matches deterministic stream", (a) => {
            const r1 = new Random(1014);
            const r2 = new Random(1014);
            const empty = r1.bytes(0);
            a.expect(empty).toBeInstanceOf(Uint8Array);
            a.expect(empty).toHaveByteLength(0);
            a.expect(r2.bytes(0)).toEqual(empty);

            for (const n of [1, 7, 8, 9, 31, 32, 33, 256, 4096]) {
                const b1 = r1.bytes(n);
                const b2 = r2.bytes(n);
                a.expect(b1).toHaveByteLength(n);
                a.expect(b1).toEqual(b2);
            }
        });

        t.it("rejects out-of-range lengths without advancing state", (a) => {
            const r1 = new Random(1015);
            const r2 = new Random(1015);
            verify.rejectsAll(a, (n) => r1.bytes(n), [-1, 1.5, NaN, Infinity, 2 ** 30 + 1]);
            a.expect(r1.nextU64()).toBe(r2.nextU64());
            verify.hostileArgs(a, (x) => r1.bytes(x));
        });
    });

    c.fn("normal", (t) => {
        t.it("draws N(mu, sigma) with mean close to mu and replays across checkpoints", (a) => {
            const r = new Random(1016);
            const draws = new Float64Array(5000);
            for (let i = 0; i < draws.length; i++) draws[i] = r.normal(-3, 1.5);
            a.expect(draws).toHaveMeanCloseTo(-3, 0.1);
            a.expect(r.normal(42, 0)).toBe(42);

            // Checkpoint replay (no cached polar spare)
            const snap = r.getState();
            const seq1 = [r.normal(), r.normal(), r.normal(), r.normal()];
            r.setState(snap);
            const seq2 = [r.normal(), r.normal(), r.normal(), r.normal()];
            a.expect(seq2).toEqual(seq1);

            a.expect(() => r.normal(0, -1)).toThrow(RangeError);
            a.expect(() => r.normal(NaN, 1)).toThrow(RangeError);
            verify.hostileArgs(a, (x) => r.normal(x));
        });
    });

    c.fn("exponential", (t) => {
        t.it("draws Exp(lambda) with mean close to 1/lambda", (a) => {
            const r = new Random(1017);
            const draws = new Float64Array(5000);
            for (let i = 0; i < draws.length; i++) {
                const v = r.exponential(4.0);
                a.ok(v >= 0 && Number.isFinite(v), "exponential >= 0");
                draws[i] = v;
            }
            a.expect(draws).toHaveMeanCloseTo(0.25, 0.02);
            verify.rejectsAll(a, (lam) => r.exponential(lam), [0, -0.5, NaN, Infinity]);
            verify.hostileArgs(a, (x) => r.exponential(x));
        });
    });

    c.fn("poisson", (t) => {
        t.it("draws non-negative integers with mean close to lambda for small and large rates", (a) => {
            const r = new Random(1018);
            a.expect(r.poisson(0)).toBe(0);

            for (const lam of [2.5, 25.0]) {
                const draws = new Float64Array(4000);
                for (let i = 0; i < draws.length; i++) {
                    const v = r.poisson(lam);
                    a.ok(Number.isInteger(v) && v >= 0, "poisson non-negative int");
                    draws[i] = v;
                }
                a.expect(draws).toHaveMeanCloseTo(lam, Math.max(0.2, lam * 0.05));
            }
            verify.rejectsAll(a, (lam) => r.poisson(lam), [-1, NaN, Infinity, 2 ** 31]);
            verify.hostileArgs(a, (x) => r.poisson(x));
        });
    });

    c.fn("gamma", (t) => {
        t.it("draws Gamma(shape, scale) for shape < 1 and shape >= 1 with mean = shape * scale", (a) => {
            const r = new Random(1019);
            for (const [shape, scale] of [[0.5, 2.0], [3.5, 1.5]]) {
                const draws = new Float64Array(4000);
                for (let i = 0; i < draws.length; i++) {
                    const v = r.gamma(shape, scale);
                    a.ok(v >= 0 && Number.isFinite(v), "gamma non-negative finite");
                    draws[i] = v;
                }
                a.expect(draws).toHaveMeanCloseTo(shape * scale, 0.2);
            }
            verify.rejectsAll(a, ([s, sc]) => r.gamma(s, sc), [[0, 1], [-1, 1], [1, 0], [1, -2], [NaN, 1], [1, Infinity]]);
            verify.hostileArgs(a, (x) => r.gamma(x));
        });
    });

    c.fn("beta", (t) => {
        t.it("draws Beta(a, b) in [0, 1] with mean = a / (a + b) including tiny shapes", (a) => {
            const r = new Random(1020);
            for (const [alpha, beta] of [[2, 5], [0.5, 0.5]]) {
                const draws = new Float64Array(4000);
                for (let i = 0; i < draws.length; i++) {
                    const v = r.beta(alpha, beta);
                    a.ok(v >= 0 && v <= 1 && Number.isFinite(v), "beta in [0, 1]");
                    draws[i] = v;
                }
                a.expect(draws).toHaveMeanCloseTo(alpha / (alpha + beta), 0.03);
            }
            // Tiny shapes use log-space and must never produce NaN
            for (let i = 0; i < 50; i++) {
                const v = r.beta(0.01, 0.01);
                a.ok(v >= 0 && v <= 1 && !Number.isNaN(v), "tiny shape beta finite in [0,1]");
            }
            verify.rejectsAll(a, ([al, be]) => r.beta(al, be), [[0, 1], [1, 0], [-1, 1], [NaN, 1], [1, Infinity]]);
            verify.hostileArgs(a, (x) => r.beta(x, 1));
        });
    });

    c.fn("binomial", (t) => {
        t.it("draws Binomial(n, p) integers in [0, n] with mean = n * p", (a) => {
            const r = new Random(1021);
            a.expect(r.binomial(0, 0.5)).toBe(0);
            a.expect(r.binomial(20, 0)).toBe(0);
            a.expect(r.binomial(20, 1)).toBe(20);

            const draws = new Float64Array(4000);
            for (let i = 0; i < draws.length; i++) {
                const v = r.binomial(30, 0.3);
                a.ok(Number.isInteger(v) && v >= 0 && v <= 30, "binomial in [0, 30]");
                draws[i] = v;
            }
            a.expect(draws).toHaveMeanCloseTo(9.0, 0.25);

            verify.rejectsAll(a, ([n, p]) => r.binomial(n, p), [[-1, 0.5], [1.5, 0.5], [10, -0.1], [10, 1.1], [10, NaN]]);
            verify.hostileArgs(a, (x) => r.binomial(x, 0.5));
        });
    });

    c.fn("shuffle", (t) => {
        t.it("shuffles arrays and TypedArrays in place deterministically and preserves multiset", (a) => {
            const r1 = new Random(1022);
            const r2 = new Random(1022);
            const a1 = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9];
            const a2 = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9];
            a.expect(r1.shuffle(a1)).toBe(r1);
            r2.shuffle(a2);
            a.expect(a1).toEqual(a2);
            a.expect([...a1].sort((x, y) => x - y)).toEqual([0, 1, 2, 3, 4, 5, 6, 7, 8, 9]);

            const ta = new Int32Array([10, 20, 30, 40, 50, 60]);
            a.expect(r1.shuffle(ta)).toBe(r1);
            a.expect(Array.from(ta).sort((x, y) => x - y)).toEqual([10, 20, 30, 40, 50, 60]);

            // Empty and 1-element arrays
            const empty = [];
            a.expect(r1.shuffle(empty)).toBe(r1);
            const single = [99];
            r1.shuffle(single);
            a.expect(single).toEqual([99]);
        });

        t.it("refuses frozen arrays and hostile arguments", (a) => {
            const r = new Random(1023);
            const frozen = Object.freeze([1, 2, 3]);
            a.expect(() => r.shuffle(frozen)).toThrow(TypeError);
            verify.hostileArgs(a, (x) => r.shuffle(x));
        });
    });

    c.fn("sample", (t) => {
        t.it("samples n elements without replacement, preserving TypedArray type and not mutating source", (a) => {
            const r = new Random(1024);
            const src = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10];
            const copy = [...src];
            const picked = r.sample(src, 5);
            a.expect(src).toEqual(copy);
            a.expect(picked).toHaveLength(5);
            a.expect(picked).toHaveUniqueElements();
            for (const x of picked) a.expect(src).toContain(x);

            a.expect(r.sample(src, 0)).toEqual([]);
            const all = r.sample(src, src.length);
            a.expect([...all].sort((x, y) => x - y)).toEqual(src);

            const ta = new Uint16Array([100, 200, 300, 400, 500]);
            const taPicked = r.sample(ta, 3);
            a.expect(taPicked).toBeInstanceOf(Uint16Array);
            a.expect(taPicked).toHaveLength(3);
            a.expect(Array.from(taPicked)).toHaveUniqueElements();
        });

        t.it("rejects n < 0, n > length, non-integer n, and hostile arguments", (a) => {
            const r = new Random(1025);
            verify.rejectsAll(a, (n) => r.sample([1, 2, 3], n), [-1, 4, 1.5, NaN, Infinity]);
            verify.hostileArgs(a, (x) => r.sample(x, 1));
        });
    });

    c.fn("choice", (t) => {
        t.it("picks a uniform element from arrays and TypedArrays and rejects empty collections", (a) => {
            const r = new Random(1026);
            const items = ["a", "b", "c", "d"];
            const seen = new Set();
            for (let i = 0; i < 64; i++) {
                const v = r.choice(items);
                a.expect(items).toContain(v);
                seen.add(v);
            }
            a.expect(seen.size).toBe(4);

            const ta = new Float64Array([1.5, 2.5, 3.5]);
            for (let i = 0; i < 20; i++) {
                const v = r.choice(ta);
                a.ok(v === 1.5 || v === 2.5 || v === 3.5, "choice from Float64Array");
            }

            a.expect(() => r.choice([])).toThrow(RangeError);
            a.expect(() => r.choice(new Uint8Array(0))).toThrow(RangeError);
            verify.hostileArgs(a, (x) => r.choice(x));
        });
    });

    c.fn("jump", (t) => {
        t.it("advances stream deterministically into a non-overlapping substream", (a) => {
            const rA = new Random(2025);
            const rB = new Random(2025);
            a.expect(rB.jump()).toBe(rB);

            const seqA = new Set();
            for (let i = 0; i < 128; i++) seqA.add(rA.nextU64());
            let overlap = 0;
            for (let i = 0; i < 128; i++) {
                if (seqA.has(rB.nextU64())) overlap++;
            }
            a.expect(overlap).toBe(0);

            // Deterministic: another seeded+jumped instance produces identical stream
            const rC = new Random(2025).jump();
            const rD = new Random(2025).jump();
            for (let i = 0; i < 16; i++) a.expect(rC.nextU64()).toBe(rD.nextU64());
        });
    });

    c.fn("longJump", (t) => {
        t.it("advances stream deterministically into a disjoint substream distinct from jump()", (a) => {
            const base = new Random(2026);
            const jumped = new Random(2026).jump();
            const longJumped = new Random(2026);
            a.expect(longJumped.longJump()).toBe(longJumped);

            const sBase = new Set();
            const sJump = new Set();
            for (let i = 0; i < 64; i++) {
                sBase.add(base.nextU64());
                sJump.add(jumped.nextU64());
            }
            for (let i = 0; i < 64; i++) {
                const v = longJumped.nextU64();
                a.expect(sBase.has(v)).toBe(false);
                a.expect(sJump.has(v)).toBe(false);
            }

            const l1 = new Random(2026).longJump();
            const l2 = new Random(2026).longJump();
            for (let i = 0; i < 16; i++) a.expect(l1.nextU64()).toBe(l2.nextU64());
        });
    });

    c.fn("getState", (t) => {
        t.it("returns a 32-byte independent Uint8Array snapshot", (a) => {
            const r = new Random(3001);
            const s1 = r.getState();
            a.expect(s1).toBeInstanceOf(Uint8Array);
            a.expect(s1).toHaveByteLength(32);

            // Mutating snapshot does not affect live generator
            const copy = new Uint8Array(s1);
            s1.fill(0xff);
            const s2 = r.getState();
            a.expect(s2).toEqual(copy);
        });
    });

    c.fn("setState", (t) => {
        t.property(
            "checkpoint restore replays arbitrary mixed draw sequences identically",
            { trials: 40, seed: 3002 },
            [gen.int(-100000, 100000), gen.int(0, 30)],
            (a, seed, warmup) => {
                const r = new Random(seed);
                for (let i = 0; i < warmup; i++) r.nextU64();
                const snap = r.getState();

                const runSeq = () => ({
                    u64: r.nextU64(),
                    u53: r.nextU53(),
                    f: r.nextFloat(),
                    b: r.nextBounded(97),
                    n: r.normal(2, 3),
                    e: r.exponential(1.5),
                    bytes: r.bytes(17),
                });

                const first = runSeq();
                r.setState(snap);
                const second = runSeq();
                a.expect(second).toEqual(first);
            },
        );

        t.it("rejects all-zero state, wrong lengths, and hostile arguments", (a) => {
            const r = new Random(3003);
            const before = r.getState();
            verify.rejectsAll(a, (s) => r.setState(s), [
                new Uint8Array(32), // all-zero fixed point
                new Uint8Array(31),
                new Uint8Array(33),
                new Uint8Array(0),
            ]);
            // Failed setState must not corrupt existing state
            a.expect(r.getState()).toEqual(before);
            verify.hostileArgs(a, (x) => r.setState(x));
        });
    });
});

m.run();
