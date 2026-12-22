// covers: contract dyna:encoding.base64URLEncode dyna:encoding.base64URLDecode -- hostile and limit inputs
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecWorst } from "./codec_cases.js";

await codecWorst(suite("encoding-base64-url-worst-case"), {
    name: "base64URL", enc: E.base64URLEncode, dec: E.base64URLDecode, encInto: E.base64UrlEncodeInto, decInto: E.base64UrlDecodeInto,
    needEnc: (n) => 4 * Math.ceil(n / 3), needDec: (s) => 3 * Math.floor((s.length + 3) / 4), linear: true, zeros: false, bad: ["+", "/", "!", "\0", "é"],
});
