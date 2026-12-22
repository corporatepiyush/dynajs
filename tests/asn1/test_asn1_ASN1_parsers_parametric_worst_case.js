// covers: contract dyna:asn1.ASN1 -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, cat, depth, enc, len, rbytes, u } from "../lib/grammar.js";
import { ASN1 } from "dyna:asn1";

const t = suite("asn1-parsers-worst-case-ASN1");

// input grammars
const tag = (r) => r.pick(["a", "b", "p", "div", "r", "ns:t", "é", "table", "tr", "td", "script", "style", "title", "textarea", "svg", "math", "template", "li", "br", "img", "select", "option", "plaintext", "noscript"]);
const tlv = (tag, body) => { const n = body.length; return cat([tag], n < 128 ? [n] : n < 256 ? [0x81, n] : [0x82, ...u(n, 2)], body); };
function der(r, d = 0) {
    if (r.bool(300)) { let v = Uint8Array.from([5, 0]); for (let i = 0, n = depth(r, 256); i < n && v.length < 60000; i++) v = tlv(0x30, v); return v; }
    if (d > 3 || r.bool()) return r.pick([() => tlv(1, [r.pick([0, 255, 1])]), () => tlv(2, rbytes(r, r.int(9))), () => tlv(3, cat([r.int(9)], rbytes(r, r.int(5)))), () => tlv(4, rbytes(r, r.int(200))), () => tlv(5, rbytes(r, r.int(2))), () => tlv(6, rbytes(r, r.int(12))), () => tlv(r.pick([12, 19, 22, 28, 30]), rbytes(r, r.int(12))), () => tlv(23, enc("240101000000Z")), () => tlv(24, enc(r.pick(["20240101000000Z", "20240230999999Z", "x"]))), () => cat([r.int(256)], u(len(r), r.int(5)), rbytes(r, r.int(5)))])();
    return tlv(r.pick([0x30, 0x31, 0xa0, 0x80, 0x24, 0x7f]), cat(...r.times(r.int(4), () => der(r, d + 1))));
}

parserCase(t, "asn1.ASN1.decode", "bytes", sanScale(30000, 3000), 1000, der, (v) => ASN1.decode(v));

await t.run();
