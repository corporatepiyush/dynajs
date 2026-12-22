// covers: contract dyna:encoding.json5Parse -- varints, JSON5, canonical JSON, JSONPath, charset detection and QR shape
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { sameBytes } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-parametric-json5Parse");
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

t.test("JSON5 syntax extensions parse; non-finite numbers round-trip", (a) => {
    for (const [s, want] of [["{a:1,}", { a: 1 }], ["[1,2,]", [1, 2]], ["'x\\'y'", "x'y"], ["0x1F", 31], ["-0X10", -16], [".5", 0.5], ["5.", 5], ["+3", 3], ["/*c*/1//d\n", 1],
        ["\"a\\\nb\"", "ab"], ["Infinity", Infinity], ["-Infinity", -Infinity], ["{$_é:null}", { $_é: null }], ["\u00a0\ufeff1", 1], ["'\\x41\\v\\0'", "A\v\0"]]) {
        a.ok(deepEqual(E.json5Parse(s), want), JSON.stringify(s));
    }
    a.ok(Number.isNaN(E.json5Parse("NaN")));
    a.ok(deepEqual(E.json5Parse(E.json5Stringify([Infinity, -Infinity])), [Infinity, -Infinity]));
    for (const s of ["", "{", "{a}", "{a:}", "[,]", "01", "'", "'\n'", "1 2", "{,}", "0x", "+", "tru"]) a.throws(() => E.json5Parse(s), undefined, JSON.stringify(s));
    a.throws(() => E.json5Parse("[".repeat(300) + "]".repeat(300)), RangeError);
});

// RFC 8785: ECMAScript number and string serialisation, members sorted by UTF-16 code units

await t.run();
