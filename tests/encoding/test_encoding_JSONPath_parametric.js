// covers: contract dyna:encoding.JSONPath -- varints, JSON5, canonical JSON, JSONPath, charset detection and QR shape
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { sameBytes } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-parametric-JSONPath");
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

t.test("JSONPath child, index, slice, wildcard, descendant and filter selectors", (a) => {
    const list = inputs("encoding/jsonpath_queries", sanScale(600, 120), (rng) => ({
        items: Array.from({ length: rng.int(9) }, () => ({ n: rng.int(20), tag: rng.pick(["x", "y"]), sub: { n: rng.int(20) } })),
        lim: rng.int(20), at: rng.int(19) - 9, lo: rng.int(10), hi: rng.int(10), step: 1 + rng.int(3),
    }));
    for (const { items, lim, at, lo, hi, step } of list) {
        const doc = { items, other: { n: 99 } };
        const q = (s) => new E.JSONPath(s);
        a.deep(q("$.items[*].n").all(doc), items.map((x) => x.n));
        a.deep(q("$['items'][" + at + "].tag").all(doc), items.at(at) ? [items.at(at).tag] : []);
        a.deep(q("$.items[" + lo + ":" + hi + ":" + step + "]").all(doc), items.slice(lo, hi).filter((_, k) => k % step === 0));
        a.deep(q("$.items[::-1]").all(doc), [...items].reverse());
        a.deep(q("$.items[?@.n < " + lim + "]").all(doc), items.filter((x) => x.n < lim));
        a.deep(q("$.items[?@.n >= " + lim + " && @.tag == 'x'].n").all(doc), items.filter((x) => x.n >= lim && x.tag === "x").map((x) => x.n));
        a.deep(q("$.items[?@.sub.n == @.n || !(@.tag != 'y')]").all(doc), items.filter((x) => x.sub.n === x.n || x.tag === "y"));
        a.deep(q("$..n").all(doc).sort((x, y) => x - y), [...items.flatMap((x) => [x.n, x.sub.n]), 99].sort((x, y) => x - y));
        a.deep(q("$.items[*].n").first(doc), items[0]?.n);
        a.deep(q("$.items[*].n").paths(doc), items.map((_, k) => "$['items'][" + k + "]['n']"));
    }
    for (const s of ["", "items", "$.", "$[", "$[?]", "$..", "$[1:2:3:4]", "$x", "$." + "a".repeat(4096)]) a.throws(() => new E.JSONPath(s), undefined, s.slice(0, 20));
});

await t.run();
