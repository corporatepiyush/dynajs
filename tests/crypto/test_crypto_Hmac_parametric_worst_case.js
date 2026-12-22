// covers: contract dyna:crypto.Hmac -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, NUM, TEXT, cat, depth, enc, json, len, rbytes, u } from "../lib/grammar.js";
import { jwtVerify, X509 } from "dyna:crypto";

const t = suite("crypto-parsers-worst-case-Hmac");

// input grammars
const tag = (r) => r.pick(["a", "b", "p", "div", "r", "ns:t", "é", "table", "tr", "td", "script", "style", "title", "textarea", "svg", "math", "template", "li", "br", "img", "select", "option", "plaintext", "noscript"]);
const b64u = (s) => enc(s).toBase64({ alphabet: "base64url", omitPadding: true });
const jwt = (r) => [b64u(r.bool() ? "{\"alg\":" + JSON.stringify(r.pick(["HS256", "HS384", "HS512", "none", "NONE", "RS256", "ML-DSA-65", "hs256", ""])) + r.pick(["", ",\"typ\":\"JWT\"", ",\"crit\":[\"x\"]", ",\"kid\":1", ",\"alg\":\"none\""]) + "}" : json(r)), b64u(r.bool() ? "{\"exp\":" + NUM(r) + ",\"nbf\":" + NUM(r) + "}" : json(r)), b64u(TEXT(r, 40))].slice(0, r.bool(8) ? r.int(3) : 3).join(".") + r.pick(["", "", ".", ".x", "="]);
const pem = (r) => "-----BEGIN " + r.pick(["CERTIFICATE", "X", "PRIVATE KEY"]) + "-----\n" + der(r).toBase64().replace(/(.{64})/g, "$1\n") + r.pick(["\n-----END CERTIFICATE-----\n", "\n-----END X-----", ""]);
const tlv = (tag, body) => { const n = body.length; return cat([tag], n < 128 ? [n] : n < 256 ? [0x81, n] : [0x82, ...u(n, 2)], body); };
function der(r, d = 0) {
    if (r.bool(300)) { let v = Uint8Array.from([5, 0]); for (let i = 0, n = depth(r, 256); i < n && v.length < 60000; i++) v = tlv(0x30, v); return v; }
    if (d > 3 || r.bool()) return r.pick([() => tlv(1, [r.pick([0, 255, 1])]), () => tlv(2, rbytes(r, r.int(9))), () => tlv(3, cat([r.int(9)], rbytes(r, r.int(5)))), () => tlv(4, rbytes(r, r.int(200))), () => tlv(5, rbytes(r, r.int(2))), () => tlv(6, rbytes(r, r.int(12))), () => tlv(r.pick([12, 19, 22, 28, 30]), rbytes(r, r.int(12))), () => tlv(23, enc("240101000000Z")), () => tlv(24, enc(r.pick(["20240101000000Z", "20240230999999Z", "x"]))), () => cat([r.int(256)], u(len(r), r.int(5)), rbytes(r, r.int(5)))])();
    return tlv(r.pick([0x30, 0x31, 0xa0, 0x80, 0x24, 0x7f]), cat(...r.times(r.int(4), () => der(r, d + 1))));
}

parserCase(t, "crypto.Hmac.jwtVerify", "text", sanScale(10000, 1000), 1000, jwt, (v) => jwtVerify(v, "k".repeat(64), { algorithms: ["HS256"] }));

await t.run();
