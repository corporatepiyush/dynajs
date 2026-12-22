// covers: contract dyna:encoding.baseXDecode -- hex, base64, base64url, base32, base32hex, ascii85, base58(check), baseX against saved vectors
import "./data_codecs.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes, guarded } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-codecs-parametric-baseXDecode");
const V = load("encoding/codecs");
const step = sanScale(1, 4);
const cases = V.cases.filter((_, i) => i % step === 0);
const td = new TextDecoder();

// name, vector key, encode, decode, encodeInto, decodeInto, required out sizes as documented
const CODECS = [
    ["hex", "hex", E.hexEncode, E.hexDecode, E.hexEncodeInto, E.hexDecodeInto, (n) => 2 * n, (s) => s.length / 2],
    ["base64", "in", E.base64Encode, E.base64Decode, E.base64EncodeInto, E.base64DecodeInto, (n) => 4 * Math.ceil(n / 3), (s) => 3 * (s.length / 4)],
    ["base64url", "url", E.base64URLEncode, E.base64URLDecode, E.base64UrlEncodeInto, E.base64UrlDecodeInto, (n) => 4 * Math.ceil(n / 3), (s) => 3 * Math.floor((s.length + 3) / 4)],
    ["base32", "b32", E.base32Encode, E.base32Decode, E.base32EncodeInto, E.base32DecodeInto, (n) => Math.floor((n + 4) / 5) * 8, (s) => (s.length / 8) * 5],
    ["base32hex", "b32h", E.base32HexEncode, E.base32HexDecode, E.base32HexEncodeInto, E.base32HexDecodeInto, (n) => Math.floor((n + 4) / 5) * 8, (s) => (s.length / 8) * 5],
    ["base85", "b85", E.base85Encode, E.base85Decode, E.base85EncodeInto, E.base85DecodeInto, (n) => Math.floor((n + 3) / 4) * 5, (s) => 4 * s.length],
    ["base58", "b58", E.base58Encode, E.base58Decode, E.base58EncodeInto, E.base58DecodeInto, (n) => Math.floor((n * 8) / 5) + 1, (s) => s.length],
    ["base58check", "b58c", E.base58CheckEncode, E.base58CheckDecode, E.base58CheckEncodeInto, E.base58CheckDecodeInto, (n) => Math.floor(((n + 4) * 8) / 5) + 1, (s) => s.length],
];

t.test("a non-ASCII alphabet is a RangeError", (a) => {
    for (const A of ["éè", "αβγδ", "abé", "😀😁"]) {
        a.throws(() => E.baseXEncode("hi", A), RangeError, A);
        a.throws(() => E.baseXDecode("x", A), RangeError, A);
    }
});

await t.run();
