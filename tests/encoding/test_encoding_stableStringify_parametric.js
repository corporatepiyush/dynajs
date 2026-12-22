// covers: contract dyna:encoding.stableStringify -- varints, JSON5, canonical JSON, JSONPath, charset detection and QR shape
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { sameBytes } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-parametric-stableStringify");
const N = sanScale(4000, 700);
const leb = (v) => { const out = []; do { const low = Number(v & 127n); v >>= 7n; out.push(v ? low | 128 : low); } while (v); return new Uint8Array(out); };
const zig = (v) => (v >= 0n ? v << 1n : ((-v) << 1n) - 1n);
const narrow = (v) => (v <= 9007199254740991n && v >= -9007199254740991n ? Number(v) : v);
const document = (rng) => {
    const KEYS = ["a", "b", "_c", "$d", "e f", "1x", "é", "", "a-b", "\n", "__k", "Z", "10", "2", "\u2028", "😀"];
    const value = (d) => {
        const k = rng.int(d > 2 ? 5 : 7);
        if (k < 5) return [null, rng.bool(), rng.int(100000) - 50000, rng.pick([0, 1.5, -2.25e-7, 1e21, 1e300, 5e-324]), rng.pick(KEYS) + rng.pick(["", "'", "\"", "\\", "\0", "\t"])][k];
        if (k === 5) return Array.from({ length: rng.int(5) }, () => value(d + 1));
        return Object.fromEntries(Array.from({ length: rng.int(5) }, () => [rng.pick(KEYS), value(d + 1)]));
    };
    return value(0);
};

const jcs = (v) => (v === null || typeof v !== "object" ? JSON.stringify(v) : Array.isArray(v) ? "[" + v.map(jcs).join(",") + "]" : "{" + Object.keys(v).sort().map((k) => JSON.stringify(k) + ":" + jcs(v[k])).join(",") + "}");

t.test("stableStringify is RFC 8785 canonical and ignores indent and key order", (a) => {
    const shuffle = (v) => (v === null || typeof v !== "object" ? v : Array.isArray(v) ? v.map(shuffle) : Object.fromEntries(Object.entries(v).reverse().map(([k, x]) => [k, shuffle(x)])));
    for (const v of inputs("encoding/canonical_documents", N, document)) {
        a.eq(E.stableStringify(v), jcs(v));
        a.eq(E.stableStringify(shuffle(v), { indent: 4 }), jcs(v));
    }
    for (const x of [NaN, Infinity, -Infinity]) a.throws(() => E.stableStringify({ x }), undefined, String(x));
});

await t.run();
