// covers: contract dyna:encoding.qrEncode -- varints, JSON5, canonical JSON, JSONPath, charset detection and QR shape
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { sameBytes } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-parametric-qrEncode");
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

t.test("QR symbols: size follows version, finder patterns are present, capacity is enforced", (a) => {
    const check = (q, label) => {
        a.eq(q.size, 17 + 4 * q.version, label);
        a.eq(q.modules.length, q.size * q.size);
        for (const [ox, oy] of [[0, 0], [q.size - 7, 0], [0, q.size - 7]]) {
            let ok = true;
            for (let y = 0; y < 7; y++) for (let x = 0; x < 7; x++) {
                const ring = Math.max(Math.abs(x - 3), Math.abs(y - 3));
                if (!!q.modules[(oy + y) * q.size + ox + x] !== (ring !== 2)) ok = false;
            }
            a.ok(ok, label + " finder at " + ox + "," + oy);
        }
    };
    for (let v = 1; v <= 40; v++) for (const ecc of ["L", "M", "Q", "H"]) {
        const q = E.qrEncode("a", { version: v, ecc, mask: v % 8 });
        a.eq(q.version, v);
        check(q, "v" + v + ecc);
    }
    for (const s of inputs("encoding/qr_text", sanScale(150, 30), (rng) => rng.ascii(rng.int(400)))) {
        check(E.qrEncode(s), "text " + s.length);
        a.ok(E.qrToString(s).length > 0);
    }
    a.eq(E.qrEncode("x".repeat(2953), { ecc: "L" }).version, 40);
    a.throws(() => E.qrEncode("x".repeat(2954), { ecc: "L" }), RangeError);
    for (const o of [{ version: 0 }, { version: 41 }, { mask: 8 }, { mask: -1 }]) a.throws(() => E.qrEncode("a", o), RangeError, JSON.stringify(o));
});

await t.run();
