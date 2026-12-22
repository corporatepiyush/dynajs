// covers: contract dyna:encoding.base64URLEncode dyna:encoding.base64URLDecode -- against saved vectors
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecBest } from "./codec_cases.js";

await codecBest(suite("encoding-base64-url-parametric"), {
    name: "base64URL", enc: E.base64URLEncode, dec: E.base64URLDecode, encInto: E.base64UrlEncodeInto, decInto: E.base64UrlDecodeInto,
    key: "url", encCap: (n) => 4 * Math.ceil(n / 3), decCap: (s) => 3 * Math.floor((s.length + 3) / 4),
});
