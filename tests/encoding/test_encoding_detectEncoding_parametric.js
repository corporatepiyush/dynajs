// covers: contract dyna:encoding.detectEncoding -- varints, JSON5, canonical JSON, JSONPath, charset detection and QR shape
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { sameBytes } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-parametric-detectEncoding");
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

t.test("detectEncoding: BOMs, ASCII, UTF-8 and the allow list", (a) => {
    const enc = new TextEncoder();
    for (const s of inputs("encoding/detect_utf8", sanScale(1500, 300), (rng) => rng.wideStr(1 + rng.int(60)).toWellFormed() + "é中")) {
        a.eq(String(E.detectEncoding(enc.encode(s))).toLowerCase(), "utf-8", JSON.stringify(s));
    }
    a.match(E.detectEncoding(new Uint8Array([0xef, 0xbb, 0xbf, 65])), /utf-?8/i);
    a.match(E.detectEncoding(new Uint8Array([0xff, 0xfe, 65, 0])), /utf-?16 ?le/i);
    a.match(E.detectEncoding(new Uint8Array([0xfe, 0xff, 0, 65])), /utf-?16 ?be/i);
    a.throws(() => E.detectEncoding(enc.encode("é中"), { allowList: ["koi8-r"] }), TypeError);
});

await t.run();
