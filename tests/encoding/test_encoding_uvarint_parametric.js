// covers: contract dyna:encoding.uvarint -- varints, JSON5, canonical JSON, JSONPath, charset detection and QR shape
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { sameBytes } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-parametric-uvarint");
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

t.test("uvarint and varint against a BigInt LEB128 reference, all entry points", (a) => {
    const list = inputs("encoding/varints", N, (rng) => {
        const u64 = () => { const v = (BigInt(rng.u32()) << 32n) | BigInt(rng.u32()); return rng.int(6) === 0 ? rng.pick([0n, 127n, 128n, (1n << 64n) - 1n, 1n << 63n, 1n << 53n]) : v >> BigInt(rng.int(64)); };
        return { u: u64(), s: BigInt.asIntN(64, u64()), offsets: [rng.int(5), rng.int(5), rng.int(6)] };
    });
    for (const { u, s, offsets } of list) {
        let turn = 0;
        for (const [value, raw, put, get, at] of [[u, u, E.putUvarint, E.uvarint, E.uvarintAt], [s, zig(s), E.putVarint, E.varint, E.varintAt]]) {
            const want = leb(raw);
            a.ok(sameBytes(put(value), want), "put " + value);
            if (Number.isSafeInteger(Number(value))) a.ok(sameBytes(put(Number(value)), want), "put number " + value);
            a.deep(get(new Uint8Array([...want, 0xff])), [narrow(value), want.length], "get " + value);
            const off = offsets[turn++], buf = new Uint8Array(off + 16).fill(0xaa);
            buf.set(want, off);
            a.eq(at(buf, off), narrow(value), "at " + value);
        }
        const off = offsets[2], buf = new Uint8Array(off + 10).fill(7), want = leb(u);
        a.eq(E.appendUvarint(buf, u, off), off + want.length);
        a.ok(sameBytes(buf.subarray(off, off + want.length), want) && buf.subarray(0, off).every((b) => b === 7));
    }
});

// documents are built once and saved; the three suites below that need one share the generator

await t.run();
