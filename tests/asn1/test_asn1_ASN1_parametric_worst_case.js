// covers: contract dyna:asn1.ASN1 -- truncated and edited DER, documented nesting and child limits, bad builder input
import "./data_asn1.js";
import { load } from "../lib/memory.js";
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, returnsOrThrowsError, nonByteSources } from "../lib/worstcase.js";
import { ASN1 } from "dyna:asn1";

const t = suite("asn1-worst-case-ASN1");
const D = load("asn1/asn1");

t.test("every truncation is refused and random edits terminate", (a) => {
    const flips = words("asn1/edits", sanScale(500, 100), 30);
    for (const [i, c] of D.cases.slice(0, flips.length).entries()) {
        const der = unb64(c.der);
        for (let n = 0; n < der.length; n += 1 + (der.length >> 5)) a.throws(() => ASN1.decode(der.subarray(0, n)), undefined, "cut " + n);
        a.throws(() => ASN1.decode(new Uint8Array([...der.subarray(0, 2000), 0])), undefined, "trailing byte");
        for (let k = 0; k < 15; k++) {
            const bad = der.slice();
            bad[flips[i][2 * k] % bad.length] ^= 1 << (flips[i][2 * k + 1] % 8);
            returnsOrThrowsError(a, () => ASN1.decode(bad), "edit");
        }
    }
});

t.test("non-DER forms are refused", (a) => {
    for (const [name, b] of [["indefinite", [0x30, 0x80, 0, 0]], ["long form short length", [0x04, 0x81, 1, 0]], ["leading zero length", [0x04, 0x82, 0, 0x81, ...Array(129).fill(0)]],
        ["padded integer", [2, 2, 0, 1]], ["padded negative", [2, 2, 0xff, 0x80]], ["empty integer", [2, 0]], ["bool 1", [1, 1, 1]], ["bad unused", [3, 2, 8, 0]],
        ["nonzero pad bits", [3, 2, 1, 1]], ["null with content", [5, 1, 0]], ["padded oid arc", [6, 3, 0x2a, 0x80, 1]], ["huge length", [4, 0x84, 0xff, 0xff, 0xff, 0xff]]]) {
        t.note?.(name);
        a.throws(() => ASN1.decode(new Uint8Array(b)), undefined, name);
    }
});

t.test("nesting up to 256 decodes and deeper is refused", (a) => {
    const wrap = (n) => { let node = ASN1.null(); for (let i = 0; i < n; i++) node = ASN1.seq([node]); return node; };
    a.ok(ASN1.decode(ASN1.encode(wrap(200))).constructed);
    a.throws(() => ASN1.decode(ASN1.encode(wrap(300))));
});

t.test("children per construct: 65536 decodes, 65537 is a RangeError", (a) => {
    const make = (n) => { const body = n * 2; const out = new Uint8Array(5 + body); out.set([0x30, 0x83, body >> 16, (body >> 8) & 255, body & 255]); for (let i = 0; i < n; i++) out[5 + i * 2] = 5; return out; };
    a.eq(ASN1.decode(make(65536)).value.length, 65536);
    a.throws(() => ASN1.decode(make(65537)), RangeError);
});

t.test("builders refuse bad input at build or encode", (a) => {
    for (const s of ["", "1", "3.0", "1.40", "1..2", "1.2.", "a.b", "1.2\0", "-1.2"]) a.throws(() => ASN1.encode(ASN1.oid(s)), undefined, "oid " + JSON.stringify(s));
    for (const u of [-1, 8, 1.5]) a.throws(() => ASN1.encode(ASN1.bitString(new Uint8Array(1), u)), undefined, "unused " + u);
    a.throws(() => ASN1.encode(ASN1.int(1n << 600n)), undefined, "int too wide");
    for (const v of [1.5, NaN, Infinity, "1", null]) a.throws(() => ASN1.encode(ASN1.int(v)), undefined, "int " + String(v));
    for (const b of nonByteSources()) { a.throws(() => ASN1.decode(b), TypeError, "decode " + typeof b); }
    const cyc = ASN1.seq([]);
    cyc.value.push(cyc);
    returnsOrThrowsError(a, () => ASN1.encode(cyc), "cyclic node");
    for (const n of [null, {}, { cls: 9, tag: -1 }, { cls: 0, tag: 16, constructed: true, value: 1 }]) returnsOrThrowsError(a, () => ASN1.encode(n), JSON.stringify(n));
});

t.test("bitString refuses an unused-bit count outside 0..7 when it is built", (a) => {
    for (const u of [-1, 8, 9, 1.5, NaN]) a.throws(() => ASN1.bitString(new Uint8Array(1), u), RangeError, "unused " + u);
    for (let u = 0; u <= 7; u++) a.ok(ASN1.bitString(new Uint8Array(1), u), "unused " + u);
});

await t.run();
