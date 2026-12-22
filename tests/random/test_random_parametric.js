// covers: contract dyna:random.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { createTracker, sanScale } from "../lib/parametric.js";
import { Random } from "dyna:random";

const t = suite("random-parametric");
const tr = createTracker("random");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.test("determinism, seed coercion, getState/setState replay, jump & longJump", (a) => {
    const r1 = new Random(42);
    const r2 = new Random(42n);
    const r3 = new Random("42");
    for (let i = 0; i < 40; i++) {
        const u1 = r1.nextU64();
        a.eq(typeof u1, "bigint");
        a.eq(u1, r2.nextU64());
        a.eq(u1, r3.nextU64());
        tr.hit("invariant", "Random.seed");
    }

    const snap = r1.getState();
    a.eq(snap.length, 32);
    const seqA = Array.from({ length: 20 }, () => r1.nextU64());
    const seqNormA = Array.from({ length: 10 }, () => r1.normal(2, 3));
    r1.setState(snap);
    const seqB = Array.from({ length: 20 }, () => r1.nextU64());
    const seqNormB = Array.from({ length: 10 }, () => r1.normal(2, 3));
    a.deep(seqA, seqB);
    a.deep(seqNormA, seqNormB);
    a.throws(() => r1.setState(new Uint8Array(32)), Error);
    a.throws(() => r1.setState(new Uint8Array(16)), Error);
    tr.hitN("invariant", 4, "Random.state");

    const j1 = new Random(99);
    const j2 = new Random(99);
    a.eq(j2.jump(), j2);
    a.ne(j1.nextU64(), j2.nextU64());
    const j3 = new Random(99);
    a.eq(j3.longJump(), j3);
    a.ne(j2.nextU64(), j3.nextU64());

    const unseeded1 = new Random();
    const unseeded2 = new Random();
    a.ok(!bytesEq(unseeded1.bytes(16), unseeded2.bytes(16)));
    tr.hitN("edge", 4, "Random.jump");
});

t.test("nextU53, nextFloat, nextBounded, bytes, fill, fillNormal, fillUniform, fillExponential", (a) => {
    const r = new Random(1401);
    const iters = sanScale(120, 45);

    for (let i = 0; i < iters; i++) {
        const u53 = r.nextU53();
        a.ok(Number.isInteger(u53) && u53 >= 0 && u53 < 9007199254740992);
        const fl = r.nextFloat();
        a.ok(fl >= 0 && fl < 1);
        const bn = r.nextBounded(i + 1);
        a.ok(Number.isInteger(bn) && bn >= 0 && bn < i + 1);
        const bb = r.nextBounded(BigInt(i + 1) * 1000000000000n);
        a.eq(typeof bb, "bigint");
        a.ok(bb >= 0n && bb < BigInt(i + 1) * 1000000000000n);
        tr.hitN("random", 4, "Random.scalars");
    }

    a.eq(r.nextBounded(1), 0);
    a.eq(r.nextBounded(1n), 0n);
    a.throws(() => r.nextBounded(0), RangeError);
    a.throws(() => r.nextBounded(-5), RangeError);
    a.throws(() => r.nextBounded(1.5), RangeError);
    a.throws(() => r.nextBounded(0n), RangeError);

    for (const n of [0, 1, 7, 16, 257]) {
        const b = r.bytes(n);
        a.eq(b.length, n);
        tr.hit("edge", "Random.bytes");
    }
    a.throws(() => r.bytes(-1), RangeError);
    a.throws(() => r.bytes(1.5), RangeError);

    const typedArrs = [
        new Uint8Array(16), new Int16Array(16), new Uint32Array(16),
        new Float64Array(16), new BigUint64Array(8),
    ];
    for (const ta of typedArrs) {
        a.eq(r.fill(ta, 2, 4), r);
        a.eq(ta[0], typeof ta[0] === "bigint" ? 0n : 0);
        a.eq(ta[1], typeof ta[1] === "bigint" ? 0n : 0);
        tr.hit("edge", "Random.fill");
    }
    a.throws(() => r.fill(new ArrayBuffer(16)), TypeError);
    a.throws(() => r.fill(new DataView(new ArrayBuffer(16))), TypeError);

    for (const ctor of [Float32Array, Float64Array]) {
        const fn = new ctor(64);
        a.eq(r.fillNormal(fn, 10, 2), r);
        a.ok(Array.from(fn).every((v) => Number.isFinite(v)));

        const fu = new ctor(64);
        a.eq(r.fillUniform(fu, -5, 7), r);
        a.ok(Array.from(fu).every((v) => v >= -5 && v < 7));

        const fe = new ctor(64);
        a.eq(r.fillExponential(fe, 2.5), r);
        a.ok(Array.from(fe).every((v) => Number.isFinite(v) && v >= 0));
        tr.hitN("edge", 3, "Random.fillDist");
    }
});

t.test("distributions (normal, exponential, poisson, gamma, beta, binomial) and collections (shuffle, sample, choice)", (a) => {
    const r = new Random(1402);
    const iters = sanScale(80, 30);

    for (let i = 0; i < iters; i++) {
        const n = r.normal(-3, 4);
        a.ok(Number.isFinite(n));
        const e = r.exponential(0.5);
        a.ok(Number.isFinite(e) && e >= 0);
        const p = r.poisson(4.5);
        a.ok(Number.isInteger(p) && p >= 0);
        const g1 = r.gamma(0.3, 2);
        const g2 = r.gamma(3.5, 1.5);
        a.ok(Number.isFinite(g1) && g1 >= 0 && Number.isFinite(g2) && g2 >= 0);
        const bt = r.beta(0.4, 2.2);
        a.ok(bt >= 0 && bt <= 1);
        const bi = r.binomial(20, 0.35);
        a.ok(Number.isInteger(bi) && bi >= 0 && bi <= 20);
        tr.hitN("random", 6, "Random.distributions");
    }

    a.eq(r.poisson(0), 0);
    a.eq(r.binomial(0, 0.5), 0);
    a.eq(r.binomial(10, 0), 0);
    a.eq(r.binomial(10, 1), 10);
    a.throws(() => r.exponential(0), RangeError);
    a.throws(() => r.poisson(-1), RangeError);
    a.throws(() => r.gamma(0, 1), RangeError);
    a.throws(() => r.beta(0, 1), RangeError);
    a.throws(() => r.binomial(10, 1.5), RangeError);
    tr.hitN("error", 5, "Random.distErrors");

    const arr = [1, 2, 3, 4, 5, 6, 7, 8];
    const shuf = arr.slice();
    a.eq(r.shuffle(shuf), r);
    a.deep(shuf.slice().sort((x, y) => x - y), arr);
    a.throws(() => r.shuffle(Object.freeze([1, 2, 3])), TypeError);

    const samp = r.sample(arr, 4);
    a.eq(samp.length, 4);
    a.eq(new Set(samp).size, 4, "sample without replacement");
    a.deep(arr, [1, 2, 3, 4, 5, 6, 7, 8], "sample does not mutate source");

    const ta = new Int32Array([10, 20, 30, 40, 50]);
    const taSamp = r.sample(ta, 3);
    a.ok(taSamp instanceof Int32Array);
    a.eq(taSamp.length, 3);
    a.eq(new Set(taSamp).size, 3);

    for (let i = 0; i < 20; i++) {
        const c = r.choice(arr);
        a.ok(arr.includes(c));
        tr.hit("random", "Random.choice");
    }
    a.throws(() => r.choice([]), RangeError);
    a.throws(() => r.sample(arr, 9), RangeError);
    tr.hitN("edge", 5, "Random.collections");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
