// covers: contract dyna:asn1.ASN1 -- random node trees: encode and decode against an X.690 DER reference
import "./data_asn1.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import { ASN1 } from "dyna:asn1";

const t = suite("asn1-vectors-parametric-ASN1");
const D = load("asn1/asn1");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);
const arg = (x) => (x && typeof x === "object" ? (x.big !== undefined ? BigInt(x.big) : x.b64 !== undefined ? unb64(x.b64) : x.kids.map(build)) : x);
const build = ([fn, ...args]) => ASN1[fn](...args.map(arg));

function matches(node, want) {
    if (node.cls !== want.cls || node.tag !== want.tag) return false;
    const w = want.value, v = node.value;
    const obj = w !== null && typeof w === "object";
    if (Array.isArray(w)) return Array.isArray(v) && v.length === w.length && w.every((x, i) => matches(v[i], x));
    if (obj && w.big !== undefined) return BigInt(v) === BigInt(w.big) && typeof v === (Math.abs(Number(w.big)) <= 2 ** 53 ? "number" : "bigint");
    if (obj && w.unused !== undefined) return v.unused === w.unused && sameBytes(v.bytes, unb64(w.b64));
    if (obj && w.b64 !== undefined) return sameBytes(v, unb64(w.b64));
    return v === w;
}

t.test("builders encode to the reference DER", (a) => {
    for (const [i, c] of cases.entries()) {
        try { a.ok(sameBytes(ASN1.encode(build(c.d)), unb64(c.der)), "#" + i + " " + JSON.stringify(c.d).slice(0, 200)); }
        catch (e) { a.ok(false, "#" + i + " " + e.message + " " + JSON.stringify(c.d).slice(0, 200)); }
    }
});

t.test("decode gives the reference tree and re-encodes byte-identically", (a) => {
    for (const [i, c] of cases.entries()) {
        const der = unb64(c.der), m = "#" + i + " " + JSON.stringify(c.d).slice(0, 200);
        try {
            const n = ASN1.decode(der);
            a.ok(matches(n, c.want), "tree " + m);
            a.ok(sameBytes(ASN1.encode(n), der), "re-encode " + m);
        } catch (e) { a.ok(false, e.message + " " + m); }
    }
});

await t.run();
