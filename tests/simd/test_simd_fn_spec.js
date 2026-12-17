// covers: contract dyna:simd.* -- function-level spec for f32/f64/i32 vector ops, activations, BLAS, gather/spmv
import { describeModule, gen, verify } from "dyna:test";
import * as S from "dyna:simd";

const m = describeModule("dyna:simd");

function close(a, b, rtol = 1e-4, atol = 1e-5) {
    if (Number.isNaN(a) && Number.isNaN(b)) return true;
    if (a === b) return true;
    return Math.abs(a - b) <= atol + rtol * Math.max(Math.abs(a), Math.abs(b));
}

function allCloseArr(got, want, rtol = 1e-4, atol = 1e-5) {
    if (got.length !== want.length) return false;
    for (let i = 0; i < got.length; i++) {
        if (!close(got[i], want[i], rtol, atol)) return false;
    }
    return true;
}

const f32ArrGen = gen.map(
    gen.array(gen.float(-20, 20), { min: 1, max: 67 }),
    (xs) => new Float32Array(xs),
);

const f32PairGen = gen.map(
    gen.array(gen.tuple(gen.float(-10, 10), gen.float(-10, 10)), { min: 1, max: 67 }),
    (pairs) => {
        const a = new Float32Array(pairs.length);
        const b = new Float32Array(pairs.length);
        for (let i = 0; i < pairs.length; i++) {
            a[i] = pairs[i][0];
            b[i] = pairs[i][1];
        }
        return [a, b];
    },
);

const f64ArrGen = gen.map(
    gen.array(gen.float(-100, 100), { min: 1, max: 67 }),
    (xs) => new Float64Array(xs),
);

const f64PairGen = gen.map(
    gen.array(gen.tuple(gen.float(-50, 50), gen.float(-50, 50)), { min: 1, max: 67 }),
    (pairs) => {
        const a = new Float64Array(pairs.length);
        const b = new Float64Array(pairs.length);
        for (let i = 0; i < pairs.length; i++) {
            a[i] = pairs[i][0];
            b[i] = pairs[i][1];
        }
        return [a, b];
    },
);

const i32ArrGen = gen.map(
    gen.array(gen.int(-10000, 10000), { min: 1, max: 67 }),
    (xs) => new Int32Array(xs),
);

const i32PairGen = gen.map(
    gen.array(gen.tuple(gen.int(-1000, 1000), gen.int(-1000, 1000)), { min: 1, max: 67 }),
    (pairs) => {
        const a = new Int32Array(pairs.length);
        const b = new Int32Array(pairs.length);
        for (let i = 0; i < pairs.length; i++) {
            a[i] = pairs[i][0];
            b[i] = pairs[i][1];
        }
        return [a, b];
    },
);

m.fn("sum", (t) => {
    t.it("matches scalar JS reference differentially and supports windows", (a) => {
        verify.differential(a, {
            gen: f32ArrGen,
            trials: 60,
            seed: 301,
            impl: (arr) => S.sum(arr),
            oracle: (arr) => {
                let s = 0;
                for (let i = 0; i < arr.length; i++) s += arr[i];
                return s;
            },
            compare: (got, want) => close(got, want, 1e-4, 1e-4),
        });
        const w = new Float32Array([1, 2, 3, 4, 5, 6]);
        a.expect(S.sum(w, 2, 3)).toBeCloseTo(12, 5);
        a.expect(S.sum(w, { offset: 1, length: 4 })).toBeCloseTo(14, 5);
        a.expect(S.sum(w, { offset: 1, limit: 2 })).toBeCloseTo(5, 5);
        a.expect(S.sum(w, {})).toBeCloseTo(21, 5);
        a.expect(S.sum(new Float32Array([1, NaN, 2]))).toBeNaN();
        a.expect(() => S.sum(w, { offset: 1 })).toThrow(TypeError);
        a.expect(() => S.sum(w, { offset: 0, length: 2, limit: 2 })).toThrow(TypeError);
        a.expect(() => S.sum(w, { bogus: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => S.sum(x));
    });
});

m.fn("max", (t) => {
    t.it("matches scalar max, handles infinities/NaN, and rejects empty", (a) => {
        verify.differential(a, {
            gen: f32ArrGen,
            trials: 60,
            seed: 302,
            impl: (arr) => S.max(arr),
            oracle: (arr) => {
                let best = -Infinity;
                for (let i = 0; i < arr.length; i++) if (arr[i] > best) best = arr[i];
                return best;
            },
        });
        a.expect(S.max(new Float32Array([-Infinity, -Infinity]))).toBe(-Infinity);
        a.expect(S.max(new Float32Array([1, NaN, 5]))).toBeNaN();
        a.expect(() => S.max(new Float32Array(0))).toThrow(RangeError);
    });
});

m.fn("min", (t) => {
    t.it("matches scalar min, handles infinities/NaN, and rejects empty", (a) => {
        verify.differential(a, {
            gen: f32ArrGen,
            trials: 60,
            seed: 303,
            impl: (arr) => S.min(arr),
            oracle: (arr) => {
                let best = Infinity;
                for (let i = 0; i < arr.length; i++) if (arr[i] < best) best = arr[i];
                return best;
            },
        });
        a.expect(S.min(new Float32Array([Infinity, Infinity]))).toBe(Infinity);
        a.expect(S.min(new Float32Array([1, NaN, 5]))).toBeNaN();
        a.expect(() => S.min(new Float32Array(0))).toThrow(RangeError);
    });
});

m.fn("argmax", (t) => {
    t.it("returns first index of maximum, ignoring NaN, and rejects empty", (a) => {
        verify.differential(a, {
            gen: f32ArrGen,
            trials: 60,
            seed: 304,
            impl: (arr) => S.argmax(arr),
            oracle: (arr) => {
                let idx = 0;
                for (let i = 1; i < arr.length; i++) if (arr[i] > arr[idx]) idx = i;
                return idx;
            },
        });
        a.expect(S.argmax(new Float32Array([1, 5, 5, 2]))).toBe(1);
        a.expect(S.argmax(new Float32Array([NaN, 2, 9, NaN]))).toBe(2);
        a.expect(() => S.argmax(new Float32Array(0))).toThrow(RangeError);
    });
});

m.fn("argmin", (t) => {
    t.it("returns first index of minimum, ignoring NaN, and rejects empty", (a) => {
        verify.differential(a, {
            gen: f32ArrGen,
            trials: 60,
            seed: 305,
            impl: (arr) => S.argmin(arr),
            oracle: (arr) => {
                let idx = 0;
                for (let i = 1; i < arr.length; i++) if (arr[i] < arr[idx]) idx = i;
                return idx;
            },
        });
        a.expect(S.argmin(new Float32Array([4, -3, -3, 1]))).toBe(1);
        a.expect(S.argmin(new Float32Array([NaN, 2, -5, NaN]))).toBe(2);
        a.expect(() => S.argmin(new Float32Array(0))).toThrow(RangeError);
    });
});

m.fn("normL1", (t) => {
    t.it("matches scalar L1 norm differentially", (a) => {
        verify.differential(a, {
            gen: f32ArrGen,
            trials: 60,
            seed: 306,
            impl: (arr) => S.normL1(arr),
            oracle: (arr) => {
                let s = 0;
                for (let i = 0; i < arr.length; i++) s += Math.abs(arr[i]);
                return s;
            },
            compare: (got, want) => close(got, want, 1e-4, 1e-4),
        });
    });
});

m.fn("normL2", (t) => {
    t.it("matches scalar L2 norm differentially", (a) => {
        verify.differential(a, {
            gen: f32ArrGen,
            trials: 60,
            seed: 307,
            impl: (arr) => S.normL2(arr),
            oracle: (arr) => {
                let s = 0;
                for (let i = 0; i < arr.length; i++) s += arr[i] * arr[i];
                return Math.sqrt(s);
            },
            compare: (got, want) => close(got, want, 1e-4, 1e-4),
        });
    });
});

m.fn("add", (t) => {
    t.it("matches elementwise scalar addition and returns out", (a) => {
        verify.differential(a, {
            gen: f32PairGen,
            trials: 50,
            seed: 308,
            impl: ([x, y]) => {
                const out = new Float32Array(x.length);
                const ret = S.add(out, x, y);
                a.expect(ret).toBe(out);
                return out;
            },
            oracle: ([x, y]) => Float32Array.from(x, (v, i) => v + y[i]),
            compare: (got, want) => allCloseArr(got, want, 1e-6, 1e-6),
        });
        a.expect(() => S.add(new Float32Array(2), new Float32Array(3), new Float32Array(3))).toThrow(RangeError);
    });
});

m.fn("sub", (t) => {
    t.it("matches elementwise scalar subtraction", (a) => {
        verify.differential(a, {
            gen: f32PairGen,
            trials: 50,
            seed: 309,
            impl: ([x, y]) => S.sub(new Float32Array(x.length), x, y),
            oracle: ([x, y]) => Float32Array.from(x, (v, i) => v - y[i]),
            compare: (got, want) => allCloseArr(got, want, 1e-6, 1e-6),
        });
    });
});

m.fn("mul", (t) => {
    t.it("matches elementwise scalar multiplication", (a) => {
        verify.differential(a, {
            gen: f32PairGen,
            trials: 50,
            seed: 310,
            impl: ([x, y]) => S.mul(new Float32Array(x.length), x, y),
            oracle: ([x, y]) => Float32Array.from(x, (v, i) => v * y[i]),
            compare: (got, want) => allCloseArr(got, want, 1e-5, 1e-5),
        });
    });
});

m.fn("div", (t) => {
    t.it("matches elementwise scalar division", (a) => {
        const x = new Float32Array([10, -6, 0, 9, 15, -21, 7]);
        const y = new Float32Array([2, 3, 5, -3, 4, -7, 2]);
        const out = S.div(new Float32Array(x.length), x, y);
        const want = Float32Array.from(x, (v, i) => v / y[i]);
        a.expect(out).toBeAllClose(want, 1e-6, 1e-6);
    });
});

m.fn("abs", (t) => {
    t.it("matches scalar Math.abs", (a) => {
        verify.differential(a, {
            gen: f32ArrGen,
            trials: 50,
            seed: 311,
            impl: (x) => S.abs(new Float32Array(x.length), x),
            oracle: (x) => Float32Array.from(x, (v) => Math.abs(v)),
            compare: (got, want) => allCloseArr(got, want, 1e-6, 1e-6),
        });
    });
});

m.fn("fma", (t) => {
    t.it("accumulates z[i] += a[i] * b[i] in place", (a) => {
        verify.differential(a, {
            gen: f32PairGen,
            trials: 50,
            seed: 312,
            impl: ([x, y]) => {
                const z = new Float32Array(x.length);
                z.fill(1.5);
                const ret = S.fma(z, x, y);
                a.expect(ret).toBe(z);
                return z;
            },
            oracle: ([x, y]) => Float32Array.from(x, (v, i) => 1.5 + v * y[i]),
            compare: (got, want) => allCloseArr(got, want, 1e-5, 1e-4),
        });
    });
});

m.fn("dot", (t) => {
    t.it("matches scalar dot product differentially", (a) => {
        verify.differential(a, {
            gen: f32PairGen,
            trials: 60,
            seed: 313,
            impl: ([x, y]) => S.dot(x, y),
            oracle: ([x, y]) => {
                let s = 0;
                for (let i = 0; i < x.length; i++) s += x[i] * y[i];
                return s;
            },
            compare: (got, want) => close(got, want, 1e-4, 1e-3),
        });
    });
});

m.fn("scale", (t) => {
    t.it("scales elements in place", (a) => {
        const x = new Float32Array([1, -2, 3.5, 0, 4, -5, 6]);
        const ret = S.scale(x, -2.5);
        a.expect(ret).toBe(x);
        a.expect(x).toBeAllClose([-2.5, 5, -8.75, 0, -10, 12.5, -15], 1e-6, 1e-6);
    });
});

m.fn("addScalar", (t) => {
    t.it("adds scalar to elements in place", (a) => {
        const x = new Float32Array([1, -2, 3, 4, 5]);
        const ret = S.addScalar(x, 10);
        a.expect(ret).toBe(x);
        a.expect(x).toBeAllClose([11, 8, 13, 14, 15], 1e-6, 1e-6);
    });
});

m.fn("axpy", (t) => {
    t.it("computes y += alpha * x in place", (a) => {
        verify.differential(a, {
            gen: f32PairGen,
            trials: 50,
            seed: 314,
            impl: ([x, y]) => {
                const yCopy = new Float32Array(y);
                S.axpy(yCopy, 2.25, x);
                return yCopy;
            },
            oracle: ([x, y]) => Float32Array.from(y, (v, i) => v + 2.25 * x[i]),
            compare: (got, want) => allCloseArr(got, want, 1e-5, 1e-4),
        });
    });
});

m.fn("affine", (t) => {
    t.it("computes a[i] = alpha * a[i] + beta in place", (a) => {
        const x = new Float32Array([0, 1, -2, 3, 4.5]);
        const ret = S.affine(x, 3, -1);
        a.expect(ret).toBe(x);
        a.expect(x).toBeAllClose([-1, 2, -7, 8, 12.5], 1e-6, 1e-6);
    });
});

m.fn("sigmoid", (t) => {
    t.it("matches 1 / (1 + exp(-x)) within fast-exp tolerance", (a) => {
        const x = new Float32Array([-6, -2, -0.5, 0, 0.5, 2, 6]);
        const want = Float32Array.from(x, (v) => 1 / (1 + Math.exp(-v)));
        S.sigmoid(x);
        a.expect(x).toBeAllClose(want, 0.05, 0.01);
    });
});

m.fn("relu", (t) => {
    t.it("clamps negative values to zero in place", (a) => {
        const x = new Float32Array([-5, -0.1, 0, 0.1, 5, 10]);
        S.relu(x);
        a.expect(x).toBeAllClose([0, 0, 0, 0.1, 5, 10], 1e-6, 1e-6);
    });
});

m.fn("relu6", (t) => {
    t.it("clamps values into [0, 6] in place", (a) => {
        const x = new Float32Array([-3, 0, 2.5, 6, 9]);
        S.relu6(x);
        a.expect(x).toBeAllClose([0, 0, 2.5, 6, 6], 1e-6, 1e-6);
    });
});

m.fn("leakyRelu", (t) => {
    t.it("applies slope to negative entries in place", (a) => {
        const x = new Float32Array([-4, -1, 0, 2, 5]);
        S.leakyRelu(x, 0.1);
        a.expect(x).toBeAllClose([-0.4, -0.1, 0, 2, 5], 1e-6, 1e-6);
    });
});

m.fn("elu", (t) => {
    t.it("matches alpha * (exp(x) - 1) for x < 0 and x for x >= 0", (a) => {
        const x = new Float32Array([-3, -1, -0.25, 0, 1, 3]);
        const alpha = 1.2;
        const want = Float32Array.from(x, (v) => (v < 0 ? alpha * (Math.exp(v) - 1) : v));
        S.elu(x, alpha);
        a.expect(x).toBeAllClose(want, 1e-5, 1e-5);
    });
});

m.fn("tanhFast", (t) => {
    t.it("matches Math.tanh within fast approximation tolerance", (a) => {
        const x = new Float32Array([-4, -1.5, -0.5, 0, 0.5, 1.5, 4]);
        const want = Float32Array.from(x, (v) => Math.tanh(v));
        S.tanhFast(x);
        a.expect(x).toBeAllClose(want, 0.05, 0.01);
    });
});

m.fn("gelu", (t) => {
    t.it("matches tanh-form GELU", (a) => {
        const x = new Float32Array([-3, -1, 0, 1, 3]);
        const c = Math.sqrt(2 / Math.PI);
        const want = Float32Array.from(x, (v) => 0.5 * v * (1 + Math.tanh(c * (v + 0.044715 * v * v * v))));
        S.gelu(x);
        a.expect(x).toBeAllClose(want, 1e-5, 1e-5);
    });
});

m.fn("silu", (t) => {
    t.it("matches x * sigmoid(x)", (a) => {
        const x = new Float32Array([-4, -1, 0, 1, 4]);
        const want = Float32Array.from(x, (v) => v / (1 + Math.exp(-v)));
        S.silu(x);
        a.expect(x).toBeAllClose(want, 0.05, 0.01);
    });
});

m.fn("softmax", (t) => {
    t.it("produces probability distribution summing to 1 and propagates NaN", (a) => {
        const x = new Float32Array([1000, 1001, 1002, 999]);
        S.softmax(x);
        let sum = 0;
        for (let i = 0; i < x.length; i++) {
            a.expect(x[i]).toBeGreaterThan(0);
            sum += x[i];
        }
        a.expect(sum).toBeCloseTo(1, 5);
        a.expect(x[2]).toBeGreaterThan(x[1]);

        const nanArr = new Float32Array([1, NaN, 2]);
        S.softmax(nanArr);
        for (let i = 0; i < nanArr.length; i++) a.expect(nanArr[i]).toBeNaN();
    });
});

m.fn("logSoftmax", (t) => {
    t.it("matches log(softmax(x)) and rejects empty arrays", (a) => {
        const x = new Float32Array([1, 2, 3, 4]);
        const sm = new Float32Array(x);
        S.softmax(sm);
        S.logSoftmax(x);
        const want = Float32Array.from(sm, (v) => Math.log(v));
        a.expect(x).toBeAllClose(want, 0.05, 0.05);
        a.expect(() => S.logSoftmax(new Float32Array(0))).toThrow(RangeError);
    });
});

m.fn("vexp", (t) => {
    t.it("matches Math.exp including underflow, overflow, and NaN", (a) => {
        const x = new Float32Array([-100, -2, 0, 1, 5, 100, NaN]);
        S.vexp(x);
        a.expect(x[0]).toBe(0);
        a.expect(x[1]).toBeCloseTo(Math.exp(-2), 5);
        a.expect(x[2]).toBeCloseTo(1, 5);
        a.expect(x[3]).toBeCloseTo(Math.E, 5);
        a.expect(x[4]).toBeCloseTo(Math.exp(5), 3);
        a.expect(x[5]).toBe(Infinity);
        a.expect(x[6]).toBeNaN();
    });
});

m.fn("vlog", (t) => {
    t.it("matches Math.log on positive inputs", (a) => {
        const x = new Float32Array([0.25, 1, Math.E, 10, 100]);
        const want = Float32Array.from(x, (v) => Math.log(v));
        S.vlog(x);
        a.expect(x).toBeAllClose(want, 1e-5, 1e-5);
    });
});

m.fn("vsqrt", (t) => {
    t.it("computes square root and clamps negative inputs to 0", (a) => {
        const x = new Float32Array([-4, 0, 1, 4, 9, 2.25]);
        S.vsqrt(x);
        a.expect(x).toBeAllClose([0, 0, 1, 2, 3, 1.5], 1e-6, 1e-6);
    });
});

m.fn("vrsqrt", (t) => {
    t.it("computes reciprocal square root and clamps non-positive inputs to 0", (a) => {
        const x = new Float32Array([-1, 0, 1, 4, 16]);
        S.vrsqrt(x);
        a.expect(x).toBeAllClose([0, 0, 1, 0.5, 0.25], 1e-3, 1e-3);
    });
});

m.fn("vinv", (t) => {
    t.it("computes reciprocal and clamps zero to 0", (a) => {
        const x = new Float32Array([0, 1, 2, -4, 0.5]);
        S.vinv(x);
        a.expect(x).toBeAllClose([0, 1, 0.5, -0.25, 2], 1e-5, 1e-5);
    });
});

m.fn("distL2", (t) => {
    t.it("matches Euclidean distance differentially", (a) => {
        verify.differential(a, {
            gen: f32PairGen,
            trials: 50,
            seed: 315,
            impl: ([x, y]) => S.distL2(x, y),
            oracle: ([x, y]) => {
                let s = 0;
                for (let i = 0; i < x.length; i++) {
                    const d = x[i] - y[i];
                    s += d * d;
                }
                return Math.sqrt(s);
            },
            compare: (got, want) => close(got, want, 1e-4, 1e-4),
        });
    });
});

m.fn("distL1", (t) => {
    t.it("matches Manhattan distance differentially", (a) => {
        verify.differential(a, {
            gen: f32PairGen,
            trials: 50,
            seed: 316,
            impl: ([x, y]) => S.distL1(x, y),
            oracle: ([x, y]) => {
                let s = 0;
                for (let i = 0; i < x.length; i++) s += Math.abs(x[i] - y[i]);
                return s;
            },
            compare: (got, want) => close(got, want, 1e-4, 1e-4),
        });
    });
});

m.fn("distCos", (t) => {
    t.it("returns 0 for parallel, 1 for orthogonal, and 2 for opposite vectors", (a) => {
        const u = new Float32Array([1, 2, 3, 4]);
        const u2 = new Float32Array([2, 4, 6, 8]);
        const neg = new Float32Array([-1, -2, -3, -4]);
        a.expect(S.distCos(u, u2)).toBeCloseTo(0, 5);
        a.expect(S.distCos(u, neg)).toBeCloseTo(2, 5);
        a.expect(S.distCos(new Float32Array([1, 0, 0]), new Float32Array([0, 1, 0]))).toBeCloseTo(1, 5);
    });
});

m.fn("distCheb", (t) => {
    t.it("matches Chebyshev (L-infinity) distance differentially", (a) => {
        verify.differential(a, {
            gen: f32PairGen,
            trials: 50,
            seed: 317,
            impl: ([x, y]) => S.distCheb(x, y),
            oracle: ([x, y]) => {
                let best = 0;
                for (let i = 0; i < x.length; i++) {
                    const d = Math.abs(x[i] - y[i]);
                    if (d > best) best = d;
                }
                return best;
            },
            compare: (got, want) => close(got, want, 1e-5, 1e-5),
        });
    });
});

m.fn("gemv", (t) => {
    t.it("supports both 6-arg and 7-arg forms matching scalar reference", (a) => {
        const A = new Float32Array([1, 2, 3, 4, 5, 6]);
        const x = new Float32Array([10, 20, 30]);
        const y6 = new Float32Array([1, 2]);
        S.gemv(y6, A, x, 2, 3, 0.5);
        a.expect(y6).toBeAllClose([140.5, 321], 1e-4, 1e-4);

        const y7 = new Float32Array([10, 20]);
        S.gemv(y7, A, x, 2, 3, 2, 0.5);
        a.expect(y7).toBeAllClose([285, 650], 1e-4, 1e-4);

        const yZero = new Float32Array([NaN, NaN]);
        S.gemv(yZero, A, x, 2, 3, 1, 0);
        a.expect(yZero).toBeAllClose([140, 320], 1e-4, 1e-4);
    });
});

m.fn("gemvT", (t) => {
    t.it("computes y = beta * y + A^T * x", (a) => {
        const A = new Float32Array([1, 2, 3, 4, 5, 6]);
        const x = new Float32Array([10, 20]);
        const y = new Float32Array([1, 2, 3]);
        S.gemvT(y, A, x, 2, 3, 2);
        a.expect(y).toBeAllClose([92, 124, 156], 1e-4, 1e-4);
    });
});

m.fn("gemm", (t) => {
    t.it("computes C = alpha * A * B + beta * C and rejects aliased output", (a) => {
        const mDim = 5;
        const nDim = 4;
        const kDim = 6;
        const A = new Float32Array(mDim * kDim);
        const B = new Float32Array(kDim * nDim);
        const C = new Float32Array(mDim * nDim);
        const ref = new Float32Array(mDim * nDim);
        for (let i = 0; i < A.length; i++) A[i] = (i % 7) - 3;
        for (let i = 0; i < B.length; i++) B[i] = (i % 5) - 2;
        for (let i = 0; i < C.length; i++) {
            C[i] = i * 0.5;
            ref[i] = C[i] * 0.25;
        }
        for (let i = 0; i < mDim; i++) {
            for (let j = 0; j < nDim; j++) {
                let s = 0;
                for (let k = 0; k < kDim; k++) s += A[i * kDim + k] * B[k * nDim + j];
                ref[i * nDim + j] += 1.5 * s;
            }
        }
        S.gemm(C, A, B, mDim, nDim, kDim, 1.5, 0.25);
        a.expect(C).toBeAllClose(ref, 1e-4, 1e-4);

        const sq = new Float32Array(4);
        a.expect(() => S.gemm(sq, sq, sq, 2, 2, 2, 1, 0)).toThrow(TypeError);
    });
});

m.fn("mean", (t) => {
    t.it("matches scalar mean and supports trailing windows", (a) => {
        const x = new Float32Array([2, 4, 6, 8, 10]);
        a.expect(S.mean(x)).toBeCloseTo(6, 5);
        a.expect(S.mean(x, 1, 3)).toBeCloseTo(6, 5);
        a.expect(S.mean(x, { offset: 2, limit: 2 })).toBeCloseTo(7, 5);
    });
});

m.fn("variance", (t) => {
    t.it("computes two-pass population variance differentially", (a) => {
        verify.differential(a, {
            gen: f32ArrGen,
            trials: 50,
            seed: 318,
            impl: (arr) => S.variance(arr),
            oracle: (arr) => {
                let s = 0;
                for (let i = 0; i < arr.length; i++) s += arr[i];
                const mu = s / arr.length;
                let v = 0;
                for (let i = 0; i < arr.length; i++) {
                    const d = arr[i] - mu;
                    v += d * d;
                }
                return v / arr.length;
            },
            compare: (got, want) => close(got, want, 1e-4, 1e-4),
        });
    });
});

m.fn("normalize", (t) => {
    t.it("z-scores an array in place to mean ~0 and variance ~1", (a) => {
        const x = new Float32Array([10, 20, 30, 40, 50]);
        const ret = S.normalize(x);
        a.expect(ret).toBe(x);
        a.expect(S.mean(x)).toBeCloseTo(0, 5);
        a.expect(S.variance(x)).toBeCloseTo(1, 4);
    });
});

m.fn("clamp", (t) => {
    t.it("clamps elements into [lo, hi] in place", (a) => {
        const x = new Float32Array([-5, 0, 2, 7, 10]);
        S.clamp(x, 1, 6);
        a.expect(x).toBeAllClose([1, 1, 2, 6, 6], 1e-6, 1e-6);
    });
});

m.fn("threshold", (t) => {
    t.it("binarizes x > t ? 1 : 0 in place", (a) => {
        const x = new Float32Array([-1, 0, 0.5, 1, 2]);
        S.threshold(x, 0.5);
        a.expect(x).toBeAllClose([0, 0, 0, 1, 1], 1e-6, 1e-6);
    });
});

m.fn("topkIndices", (t) => {
    t.it("returns top-k indices descending, ties by lower index, NaN last", (a) => {
        const vals = new Float32Array([3, NaN, 9, 5, 9, 1]);
        const top = S.topkIndices(vals, 4);
        a.expect(top).toBeInstanceOf(Uint32Array);
        a.expect(Array.from(top)).toEqual([2, 4, 3, 0]);
    });
});

m.fn("f64Sum", (t) => {
    t.it("matches scalar float64 sum differentially", (a) => {
        verify.differential(a, {
            gen: f64ArrGen,
            trials: 60,
            seed: 319,
            impl: (arr) => S.f64Sum(arr),
            oracle: (arr) => {
                let s = 0;
                for (let i = 0; i < arr.length; i++) s += arr[i];
                return s;
            },
            compare: (got, want) => close(got, want, 1e-11, 1e-11),
        });
    });
});

m.fn("f64Mean", (t) => {
    t.it("matches scalar float64 mean", (a) => {
        const x = new Float64Array([1.5, 2.5, 3.5, 4.5]);
        a.expect(S.f64Mean(x)).toBeCloseTo(3, 12);
    });
});

m.fn("f64Variance", (t) => {
    t.it("matches scalar float64 population variance", (a) => {
        const x = new Float64Array([2, 4, 4, 4, 5, 5, 7, 9]);
        a.expect(S.f64Variance(x)).toBeCloseTo(4, 12);
    });
});

m.fn("f64Dot", (t) => {
    t.it("matches scalar float64 dot differentially", (a) => {
        verify.differential(a, {
            gen: f64PairGen,
            trials: 60,
            seed: 320,
            impl: ([x, y]) => S.f64Dot(x, y),
            oracle: ([x, y]) => {
                let s = 0;
                for (let i = 0; i < x.length; i++) s += x[i] * y[i];
                return s;
            },
            compare: (got, want) => close(got, want, 1e-11, 1e-10),
        });
    });
});

m.fn("f64Max", (t) => {
    t.it("returns bit-exact float64 maximum and rejects empty", (a) => {
        a.expect(S.f64Max(new Float64Array([-3.5, 9.25, 1.1]))).toBe(9.25);
        a.expect(() => S.f64Max(new Float64Array(0))).toThrow(RangeError);
    });
});

m.fn("f64Min", (t) => {
    t.it("returns bit-exact float64 minimum and rejects empty", (a) => {
        a.expect(S.f64Min(new Float64Array([-3.5, 9.25, 1.1]))).toBe(-3.5);
        a.expect(() => S.f64Min(new Float64Array(0))).toThrow(RangeError);
    });
});

m.fn("f64Scale", (t) => {
    t.it("scales Float64Array in place bit-exact", (a) => {
        const x = new Float64Array([1.5, -2.5, 4]);
        const ret = S.f64Scale(x, 2);
        a.expect(ret).toBe(x);
        a.expect(Array.from(x)).toEqual([3, -5, 8]);
    });
});

m.fn("f64Axpy", (t) => {
    t.it("computes y += alpha * x over Float64Array", (a) => {
        const y = new Float64Array([1, 2, 3]);
        const x = new Float64Array([4, 5, 6]);
        const ret = S.f64Axpy(y, 0.5, x);
        a.expect(ret).toBe(y);
        a.expect(y).toBeAllClose([3, 4.5, 6], 1e-12, 1e-12);
    });
});

m.fn("i32Sum", (t) => {
    t.it("matches exact integer sum differentially", (a) => {
        verify.differential(a, {
            gen: i32ArrGen,
            trials: 60,
            seed: 321,
            impl: (arr) => S.i32Sum(arr),
            oracle: (arr) => {
                let s = 0;
                for (let i = 0; i < arr.length; i++) s += arr[i];
                return s;
            },
        });
    });
});

m.fn("i32Mean", (t) => {
    t.it("computes exact int64-accumulated mean", (a) => {
        a.expect(S.i32Mean(new Int32Array([10, 20, 30, 40]))).toBe(25);
    });
});

m.fn("i32Min", (t) => {
    t.it("returns exact Int32Array minimum and rejects empty", (a) => {
        a.expect(S.i32Min(new Int32Array([5, -100, 42]))).toBe(-100);
        a.expect(() => S.i32Min(new Int32Array(0))).toThrow(RangeError);
    });
});

m.fn("i32Max", (t) => {
    t.it("returns exact Int32Array maximum and rejects empty", (a) => {
        a.expect(S.i32Max(new Int32Array([5, -100, 42]))).toBe(42);
        a.expect(() => S.i32Max(new Int32Array(0))).toThrow(RangeError);
    });
});

m.fn("i32Dot", (t) => {
    t.it("matches exact scalar integer dot product differentially", (a) => {
        verify.differential(a, {
            gen: i32PairGen,
            trials: 60,
            seed: 322,
            impl: ([x, y]) => S.i32Dot(x, y),
            oracle: ([x, y]) => {
                let s = 0;
                for (let i = 0; i < x.length; i++) s += x[i] * y[i];
                return s;
            },
        });
    });
});

m.fn("i32Add", (t) => {
    t.it("wraps modulo 2^32 like (a + b) | 0", (a) => {
        const aArr = new Int32Array([2147483647, -2147483648, 10, -5]);
        const bArr = new Int32Array([1, -1, 20, 15]);
        const out = S.i32Add(new Int32Array(4), aArr, bArr);
        a.expect(Array.from(out)).toEqual([-2147483648, 2147483647, 30, 10]);
    });
});

m.fn("i32Mul", (t) => {
    t.it("keeps low 32 bits like Math.imul", (a) => {
        verify.differential(a, {
            gen: i32PairGen,
            trials: 50,
            seed: 323,
            impl: ([x, y]) => Array.from(S.i32Mul(new Int32Array(x.length), x, y)),
            oracle: ([x, y]) => Array.from(x, (v, i) => Math.imul(v, y[i])),
        });
    });
});

m.fn("i32Scale", (t) => {
    t.it("scales Int32Array in place with low-32-bit wrap", (a) => {
        const x = new Int32Array([1, -2, 100000, 0]);
        const ret = S.i32Scale(x, 3);
        a.expect(ret).toBe(x);
        a.expect(Array.from(x)).toEqual([3, -6, 300000, 0]);
    });
});

m.fn("cumsum", (t) => {
    t.it("computes inclusive prefix sums in place for Int32Array, Float32Array, and Float64Array", (a) => {
        const i32 = new Int32Array([1, 2, 3, -4, 5]);
        S.cumsum(i32);
        a.expect(Array.from(i32)).toEqual([1, 3, 6, 2, 7]);

        const f32 = new Float32Array([0.5, 1.5, 2.0, -1.0]);
        S.cumsum(f32);
        a.expect(f32).toBeAllClose([0.5, 2.0, 4.0, 3.0], 1e-6, 1e-6);

        const f64 = new Float64Array([1e12, 1, 2, -1e12]);
        S.cumsum(f64);
        a.expect(Array.from(f64)).toEqual([1e12, 1e12 + 1, 1e12 + 3, 3]);
    });
});

m.fn("cummax", (t) => {
    t.it("computes inclusive prefix maximum in place for Int32Array and Float32Array", (a) => {
        const i32 = new Int32Array([3, 1, 5, 2, 5, 9]);
        S.cummax(i32);
        a.expect(Array.from(i32)).toEqual([3, 3, 5, 5, 5, 9]);

        const f32 = new Float32Array([-2, -5, 0, -1, 4.5, 2]);
        S.cummax(f32);
        a.expect(f32).toBeAllClose([-2, -2, 0, 0, 4.5, 4.5], 1e-6, 1e-6);
    });
});

m.fn("gather", (t) => {
    t.it("gathers elements by index and validates bounds before writing", (a) => {
        const src = new Float32Array([10, 20, 30, 40]);
        const idx = new Int32Array([3, 1, 1, 0]);
        const out = new Float32Array(4);
        S.gather(out, src, idx);
        a.expect(out).toBeAllClose([40, 20, 20, 10], 1e-6, 1e-6);

        const untouched = new Float32Array([9, 9]);
        a.expect(() => S.gather(untouched, src, new Int32Array([0, 99]))).toThrow(RangeError);
        a.expect(Array.from(untouched)).toEqual([9, 9]);
        a.expect(() => S.gather(src, src, idx)).toThrow(RangeError);
    });
});

m.fn("f64Gather", (t) => {
    t.it("gathers Float64Array elements by index and checks bounds", (a) => {
        const src = new Float64Array([1.5, 2.5, 3.5]);
        const out = new Float64Array(3);
        S.f64Gather(out, src, new Int32Array([2, 0, 2]));
        a.expect(Array.from(out)).toEqual([3.5, 1.5, 3.5]);
        a.expect(() => S.f64Gather(out, src, new Int32Array([-1, 0, 0]))).toThrow(RangeError);
    });
});

m.fn("scatterAdd", (t) => {
    t.it("accumulates vals into dst at idx in order and validates bounds first", (a) => {
        const dst = new Float32Array([1, 2, 3, 4]);
        const idx = new Int32Array([1, 3, 1]);
        const vals = new Float32Array([10, 20, 5]);
        S.scatterAdd(dst, idx, vals);
        a.expect(dst).toBeAllClose([1, 17, 3, 24], 1e-6, 1e-6);

        const guard = new Float32Array([5, 6]);
        a.expect(() => S.scatterAdd(guard, new Int32Array([0, 5]), new Float32Array([1, 1]))).toThrow(RangeError);
        a.expect(Array.from(guard)).toEqual([5, 6]);
    });
});

m.fn("f64ScatterAdd", (t) => {
    t.it("accumulates Float64Array scatter-add", (a) => {
        const dst = new Float64Array([0, 10, 20]);
        S.f64ScatterAdd(dst, new Int32Array([0, 2, 0]), new Float64Array([1.5, 2.5, 3.5]));
        a.expect(Array.from(dst)).toEqual([5, 10, 22.5]);
    });
});

m.fn("gatherAdd", (t) => {
    t.it("accumulates dst[i] += src[idx[i]] and validates bounds", (a) => {
        const dst = new Float32Array([1, 2, 3]);
        const src = new Float32Array([10, 20, 30, 40]);
        const idx = new Int32Array([3, 0, 2]);
        S.gatherAdd(dst, src, idx);
        a.expect(dst).toBeAllClose([41, 12, 33], 1e-6, 1e-6);
        a.expect(() => S.gatherAdd(dst, src, new Int32Array([0, 99, 1]))).toThrow(RangeError);
    });
});

m.fn("f64GatherAdd", (t) => {
    t.it("accumulates Float64Array gather-add", (a) => {
        const dst = new Float64Array([1, 2]);
        const src = new Float64Array([10.5, 20.5, 30.5]);
        S.f64GatherAdd(dst, src, new Int32Array([2, 1]));
        a.expect(Array.from(dst)).toEqual([31.5, 22.5]);
    });
});

m.fn("spmv", (t) => {
    t.it("computes CSR y = A * x including duplicate columns and rejects invalid layout", (a) => {
        const values = new Float32Array([2, 3, 1, 4, 5]);
        const columns = new Int32Array([0, 2, 2, 1, 0]);
        const rowPointers = new Int32Array([0, 3, 3, 5]);
        const x = new Float32Array([10, 20, 30]);
        const y = new Float32Array([99, 99, 99]);
        S.spmv(y, values, columns, rowPointers, x);
        a.expect(y).toBeAllClose([140, 0, 130], 1e-5, 1e-5);

        a.expect(() => S.spmv(y, values, new Int32Array([0, 99, 2, 1, 0]), rowPointers, x)).toThrow(RangeError);
    });
});

m.fn("f64Spmv", (t) => {
    t.it("computes bit-exact float64 CSR sparse matrix-vector product", (a) => {
        const values = new Float64Array([1.5, -2.5, 3.0]);
        const columns = new Int32Array([1, 0, 2]);
        const rowPointers = new Int32Array([0, 2, 3]);
        const x = new Float64Array([4, 6, 8]);
        const y = new Float64Array(2);
        S.f64Spmv(y, values, columns, rowPointers, x);
        a.expect(Array.from(y)).toEqual([-1, 24]);
    });
});

m.fn("prototypeIntegrity", (t) => {
    t.it("leaves built-in prototypes clean across SIMD kernels", (a) => {
        verify.prototypeIntegrity(a, () => {
            const x = new Float32Array([1, 2, 3, 4]);
            S.sum(x);
            S.softmax(x);
            S.topkIndices(x, 2);
            S.cumsum(new Int32Array([1, 2, 3]));
        });
    });
});

m.run();
