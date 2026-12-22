// covers: contract dyna:protobuf.Proto -- truncated and random wire bytes, range errors, nesting cap, bad descriptors
import "./data_protobuf.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, returnsOrThrowsError, nonByteSources } from "../lib/worstcase.js";
import { Proto } from "dyna:protobuf";

const t = suite("protobuf-worst-case-Proto");
const D = load("protobuf/protobuf");
const S = (type, extra) => ({ fields: [{ name: "x", number: 1, type, ...extra }] });

t.test("every truncation and random edits of valid messages terminate", (a) => {
    const damage = inputs("protobuf/damage", sanScale(400, 80), (rng) => ({ flips: Array.from({ length: 40 }, () => rng.u32()), noise: rng.bytes(rng.int(40)) }));
    for (const [i, c] of D.cases.slice(0, damage.length).entries()) {
        const { flips, noise } = damage[i];
        const wire = unb64(c.wire);
        for (let n = 0; n < wire.length; n += 1 + (wire.length >> 5)) returnsOrThrowsError(a, () => Proto.decode(wire.subarray(0, n), c.schema), "cut " + n);
        for (let k = 0; k < 20 && wire.length; k++) {
            const bad = wire.slice();
            bad[flips[2 * k] % bad.length] ^= 1 << (flips[2 * k + 1] % 8);
            returnsOrThrowsError(a, () => Proto.decode(bad, c.schema), "edit");
        }
        returnsOrThrowsError(a, () => Proto.decode(noise, c.schema), "noise");
    }
});

t.test("integer ranges are strict", (a) => {
    for (const [type, bad] of [["int32", [2 ** 31, -(2 ** 31) - 1, 1.5, "1", NaN]], ["sint32", [2 ** 31]], ["sfixed32", [-(2 ** 31) - 1]], ["uint32", [-1, 2 ** 32]], ["fixed32", [-1, 2 ** 32]],
        ["int64", [1n << 63n, -(1n << 63n) - 1n, 1.5]], ["uint64", [-1n, 1n << 64n, -1]], ["fixed64", [-1n, 1n << 64n]], ["bool", [1, "true"]], ["string", [1, {}]], ["bytes", ["a", 1]]]) {
        for (const v of bad) a.throws(() => Proto.encode({ x: v }, S(type)), undefined, type + " " + String(v));
    }
});

t.test("nesting beyond 64 is refused on decode", (a) => {
    const rec = { fields: [{ name: "c", number: 1, type: "message" }] };
    rec.fields[0].message = rec;
    const wrap = (n) => { let b = new Uint8Array(0); for (let i = 0; i < n; i++) b = new Uint8Array([10, ...(b.length < 128 ? [b.length] : [(b.length & 127) | 128, b.length >> 7]), ...b]); return b; };
    returnsOrThrowsError(a, () => Proto.decode(wrap(60), rec), "60 deep");
    for (const n of [70, 200, 2000]) a.throws(() => Proto.decode(wrap(n), rec), undefined, n + " deep");
});

t.test("bad descriptors and input types", (a) => {
    for (const s of [null, undefined, 1, {}, { fields: 1 }, { fields: [null] }, S("nope"), { fields: [{ name: "x", number: 0, type: "int32" }] },
        { fields: [{ name: "x", number: -1, type: "int32" }] }, { fields: [{ name: "x", number: 536870912, type: "int32" }] }]) {
        a.throws(() => Proto.encode({ x: 1 }, s), undefined, JSON.stringify(s));
    }
    for (const b of nonByteSources()) a.throws(() => Proto.decode(b, S("int32")), TypeError, typeof b);
});

t.test("__proto__ field names stay own data", (a) => {
    const s = { fields: [{ name: "__proto__", number: 1, type: "int32" }] };
    returnsOrThrowsError(a, () => Proto.decode(new Uint8Array([8, 1]), s), "decode");
    a.eq(Object.getPrototypeOf({}), Object.prototype);
});

t.test("64-bit values past 2^53 on the wire decode exactly or throw, never round", (a) => {
    for (const v of [(1n << 53n) + 1n, (1n << 63n) - 1n, 1n << 62n]) {
        const out = [8];
        for (let x = v; ; x >>= 7n) { out.push(Number(x & 127n) | (x >> 7n ? 128 : 0)); if (!(x >> 7n)) break; }
        for (const type of ["int64", "uint64"]) {
            let got;
            try { got = Proto.decode(new Uint8Array(out), S(type)).x; } catch (e) { a.ok(e instanceof Error); continue; }
            a.eq(BigInt(got), v, type + " " + v);
        }
    }
});

await t.run();
