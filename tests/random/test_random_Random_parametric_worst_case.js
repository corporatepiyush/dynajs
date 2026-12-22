// covers: contract dyna:random.Random -- hostile arguments, buffers that change mid-call, frozen and huge inputs
import { suite } from "../lib/kit.js";
import { sanScale, EDGE_FLOATS } from "../lib/parametric.js";
import { returnsOrThrowsError, throwingCoercer, hostileProxy, detachedView, sharedView, guarded } from "../lib/worstcase.js";
import { Random } from "dyna:random";

const t = suite("random-worst-case-Random");
const DRAWS = ["nextBounded", "normal", "exponential", "poisson", "gamma", "beta", "binomial", "bytes"];

t.test("every distribution on every edge value returns or throws an Error", (a) => {
    const r = new Random(1);
    for (const fn of DRAWS) for (const v of [...EDGE_FLOATS, undefined, null, "3", 1n << 70n, {}]) {
        if (fn === "bytes" && v > 1 << 20) continue;
        for (const w of [1, 0.5, v]) returnsOrThrowsError(a, () => r[fn](v, w), fn + " " + typeof v);
    }
});

t.test("throwing and re-entrant coercions leave the generator usable", (a) => {
    const marker = new Error("marker");
    for (const fn of DRAWS) {
        const r = new Random(2);
        returnsOrThrowsError(a, () => r[fn](throwingCoercer(marker), 1), fn);
        const again = new Random(3);
        returnsOrThrowsError(a, () => r[fn]({ valueOf() { r.setState(again.getState()); return 2; } }, 1), "re-entrant " + fn);
        a.eq(typeof r.nextU64(), "bigint");
    }
});

t.test("fill writes only inside the view it was given", (a) => {
    const r = new Random(4);
    for (const fn of ["fill", "fillNormal", "fillUniform", "fillExponential"]) for (const n of [0, 1, 2, 3, 7, 64, 1001]) {
        const g = guarded(n * 8);
        r[fn](new Float64Array(g.view.buffer, g.view.byteOffset, n));
        a.ok(g.intact(), fn + " " + n);
    }
    for (const fn of ["fill", "fillNormal", "fillUniform", "fillExponential", "shuffle"]) {
        for (const bad of [null, 1, "x", {}, new DataView(new ArrayBuffer(8))]) a.throws(() => r[fn](bad), undefined, fn + " " + String(bad));
        returnsOrThrowsError(a, () => r[fn](detachedView()), fn + " detached");
        returnsOrThrowsError(a, () => r[fn](sharedView()), fn + " shared");
    }
    for (const args of [[-1], [9], [0, 9], [0, -1], [1.5], [2 ** 53]]) {
        const u = new Uint8Array(8);
        returnsOrThrowsError(a, () => r.fill(u, ...args), "window " + args);
    }
    const buf = new Uint8Array(new ArrayBuffer(4096, { maxByteLength: 4096 }));
    returnsOrThrowsError(a, () => r.fill(buf, { valueOf() { buf.buffer.resize(0); return 0; } }, 100), "shrunk mid-call");
});

t.test("shuffle and sample on getters, proxies and self-mutating arrays", (a) => {
    const r = new Random(5);
    for (const fn of ["shuffle", "sample", "choice"]) {
        returnsOrThrowsError(a, () => r[fn](hostileProxy(new Error("marker"), [1, 2, 3]), 2), fn + " proxy");
        const arr = [1, 2, 3, 4, 5];
        Object.defineProperty(arr, 1, { get() { arr.length = 0; return 9; }, set() { throw new Error("set"); }, configurable: true });
        returnsOrThrowsError(a, () => r[fn](arr, 3), fn + " mutating");
        returnsOrThrowsError(a, () => r[fn]({ length: 2 ** 40 }, 1), fn + " array-like");
    }
});

t.test("a large fill and many small draws complete", (a) => {
    const r = new Random(6), n = sanScale(64 << 20, 1 << 20);
    const b = r.bytes(n);
    a.eq(b.length, n);
    let ones = 0;
    for (let i = 0; i < n; i += 997) ones += b[i] & 1;
    const seen = Math.ceil(n / 997);
    a.ok(Math.abs(ones / seen - 0.5) < 6 * 0.5 / Math.sqrt(seen), "low bit balance " + ones / seen);
});

await t.run();
