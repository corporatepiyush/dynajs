// covers: contract dyna:encoding.base32Encode dyna:encoding.base32Decode -- hostile and limit inputs
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecWorst } from "./codec_cases.js";

await codecWorst(suite("encoding-base32-worst-case"), {
    name: "base32", enc: E.base32Encode, dec: E.base32Decode, encInto: E.base32EncodeInto, decInto: E.base32DecodeInto,
    needEnc: (n) => Math.floor((n + 4) / 5) * 8, needDec: (s) => (s.length / 8) * 5, linear: true, zeros: false, bad: ["1", "0", "8", "!", "\0"],
});
