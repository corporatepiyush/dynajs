// covers: contract dyna:random.Random -- the generator against a BigInt xoshiro256** started from states given to setState
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { sameBytes } from "../lib/worstcase.js";
import { Random } from "dyna:random";

const t = suite("random-reference-parametric-Random");
const M = (1n << 64n) - 1n;
const rotl = (x, k) => ((x << k) | (x >> (64n - k))) & M;

function step(s) {
    const out = (rotl((s[1] * 5n) & M, 7n) * 9n) & M;
    const tmp = (s[1] << 17n) & M;
    s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3]; s[2] ^= tmp; s[3] = rotl(s[3], 45n);
    return out;
}
const JUMP = [0x180ec6d33cfd0aban, 0xd5a61266f0c9392cn, 0xa9582618e03fc9aan, 0x39abdc4529b1661cn];
const LONG = [0x76e15d3efefdcbbfn, 0xc5004e441c522fb3n, 0x77710069854ee241n, 0x39109bb02acbe635n];
function jump(s, poly) {
    const acc = [0n, 0n, 0n, 0n];
    for (const word of poly) for (let b = 0n; b < 64n; b++) {
        if (word & (1n << b)) for (let i = 0; i < 4; i++) acc[i] ^= s[i];
        step(s);
    }
    s.splice(0, 4, ...acc);
}
const stateBytes = (s) => new Uint8Array(BigUint64Array.from(s).buffer);
const states = (which, n) => inputs("random/states_" + which, n, (rng, i) => Array.from({ length: 4 }, (_, k) => (i < 4 ? (k === i ? 1n : 0n) : (BigInt(rng.u32()) << 32n) | BigInt(rng.u32()))));

t.test("setState then nextU64, nextU53 and getState follow the reference", (a) => {
    for (const s of states(1, sanScale(300, 60))) {
        const r = new Random(1);
        r.setState(stateBytes(s));
        for (let i = 0; i < 40; i++) a.eq(r.nextU64(), step(s));
        a.ok(sameBytes(r.getState(), stateBytes(s)), "state after 40 draws");
        a.eq(r.nextU53(), Number(step(s) >> 11n));
    }
});

t.test("jump and longJump are the published polynomials", (a) => {
    for (const s of states(2, sanScale(60, 12))) {
        const r = new Random(1);
        r.setState(stateBytes(s));
        a.ok(r.jump() === r);
        jump(s, JUMP);
        a.ok(sameBytes(r.getState(), stateBytes(s)), "jump");
        r.longJump();
        jump(s, LONG);
        a.ok(sameBytes(r.getState(), stateBytes(s)), "longJump");
    }
});

t.test("same seed, same stream across every method; coerced seed spellings agree", (a) => {
    for (const seed of inputs("random/seeds", sanScale(400, 80), (rng) => rng.u32())) {
        const draw = (r) => [r.nextU64(), r.nextFloat(), r.nextBounded(1 + seed), r.nextBounded(10n ** 25n % M), r.normal(), r.exponential(2), r.poisson(seed % 500),
            r.gamma(0.5 + (seed % 9)), r.beta(2, 3), r.binomial(seed % 1000, 0.37), ...r.bytes(17), ...((x) => (r.shuffle(x), x))([1, 2, 3, 4, 5]), ...r.sample([1, 2, 3, 4, 5], 3), r.choice([7, 8, 9])];
        const first = draw(new Random(seed));
        a.deep(draw(new Random(seed)), first, "seed " + seed);
        a.deep(draw(new Random(BigInt(seed))), first, "bigint seed " + seed);
        const r = new Random(seed), snap = r.getState();
        draw(r); r.setState(snap);
        a.deep(draw(r), first, "replay from snapshot " + seed);
    }
});

t.test("ranges: floats, bounded, distributions stay in their support", (a) => {
    const r = new Random(4);
    for (let i = 0; i < sanScale(60000, 8000); i++) {
        const f = r.nextFloat();
        if (!(f >= 0 && f < 1)) a.ok(false, "float " + f);
        const bound = 1 + (i % 1000), v = r.nextBounded(bound);
        if (!(Number.isInteger(v) && v >= 0 && v < bound)) a.ok(false, "bounded " + v + " of " + bound);
        const big = (1n << BigInt(i % 64)) + 1n, w = r.nextBounded(big);
        if (!(w >= 0n && w < big)) a.ok(false, "bounded big " + w);
        const b = r.beta(0.01 + (i % 5), 0.01 + (i % 7));
        if (!(b >= 0 && b <= 1)) a.ok(false, "beta " + b);
        const n = i % 50, k = r.binomial(n, (i % 11) / 10);
        if (!(k >= 0 && k <= n)) a.ok(false, "binomial " + k + "/" + n);
    }
    a.ok(true);
});

t.test("sample moments are within six standard errors", (a) => {
    const r = new Random(5), n = sanScale(200000, 30000);
    for (const [name, draw, mean, sd] of [["float", () => r.nextFloat(), 0.5, Math.sqrt(1 / 12)], ["normal", () => r.normal(3, 2), 3, 2], ["exponential", () => r.exponential(0.5), 2, 2],
        ["poisson small", () => r.poisson(3.5), 3.5, Math.sqrt(3.5)], ["poisson large", () => r.poisson(5000), 5000, Math.sqrt(5000)], ["gamma<1", () => r.gamma(0.3, 2), 0.6, Math.sqrt(1.2)],
        ["gamma", () => r.gamma(9, 0.5), 4.5, 1.5], ["beta", () => r.beta(2, 5), 2 / 7, Math.sqrt(10 / 392)], ["binomial", () => r.binomial(1000, 0.3), 300, Math.sqrt(210)]]) {
        let sum = 0;
        for (let i = 0; i < n; i++) sum += draw();
        a.ok(Math.abs(sum / n - mean) < (6 * sd) / Math.sqrt(n), name + " mean " + sum / n + " expected " + mean);
    }
});

t.test("shuffle permutes; sample takes without replacement; fill respects its window", (a) => {
    const r = new Random(6);
    const windows = inputs("random/windows", sanScale(2000, 400), (rng) => { const n = rng.int(50), off = rng.int(21); return { n, k: rng.int(n + 1), off, len: rng.int(21 - off) }; });
    for (const { n, k, off, len } of windows) {
        const src = Int32Array.from({ length: n }, (_, k) => k);
        const sh = src.slice();
        a.ok(r.shuffle(sh) === r, "returns this");
        a.deep(Array.from(sh).sort((x, y) => x - y), Array.from(src));
        const s = r.sample(src, k);
        a.ok(s instanceof Int32Array && s.length === k && new Set(s).size === k && s.every((v) => v >= 0 && v < src.length), "sample " + k + " of " + src.length);
        const u = new Uint16Array(20).fill(0xabcd);
        r.fill(u, off, len);
        a.ok(u.every((v, j) => (j >= off && j < off + len) || v === 0xabcd), "window " + off + "+" + len);
    }
});

t.test("bad arguments are refused", (a) => {
    const r = new Random(8);
    for (const b of [0, -1, 1.5, NaN, 2 ** 53 + 2, 0n]) a.throws(() => r.nextBounded(b), undefined, "bound " + b);
    for (const n of [-1, 1.5, 2 ** 30 + 1, NaN]) a.throws(() => r.bytes(n), RangeError, "bytes " + n);
    for (const l of [0, -1, NaN, Infinity]) {
        a.throws(() => r.exponential(l), undefined, "lambda " + l);
        a.throws(() => r.gamma(l), undefined, "shape " + l);
        a.throws(() => r.beta(l, 1), undefined, "beta " + l);
    }
    for (const p of [-0.1, 1.1, NaN]) a.throws(() => r.binomial(10, p), undefined, "p " + p);
    for (const l of [-1, 2 ** 31, NaN]) a.throws(() => r.poisson(l), undefined, "poisson " + l);
    for (const s of [new Uint8Array(31), new Uint8Array(33), new Uint8Array(32)]) a.throws(() => r.setState(s), undefined, "state " + s.length);
    a.throws(() => r.choice([]), RangeError);
    a.throws(() => r.sample([1], 2), undefined);
    a.throws(() => r.shuffle(Object.freeze([1, 2])), undefined);
    for (const v of [new DataView(new ArrayBuffer(4)), new ArrayBuffer(4), [1]]) a.throws(() => r.fill(v), TypeError);
});

await t.run();
