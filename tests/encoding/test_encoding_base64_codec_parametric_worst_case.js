// covers: contract dyna:encoding.base64Encode dyna:encoding.base64Decode -- hostile and limit inputs
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecWorst } from "./codec_cases.js";

await codecWorst(suite("encoding-base64-worst-case"), {
    name: "base64", enc: E.base64Encode, dec: E.base64Decode, encInto: E.base64EncodeInto, decInto: E.base64DecodeInto,
    needEnc: (n) => 4 * Math.ceil(n / 3), needDec: (s) => 3 * (s.length / 4), linear: true, zeros: false, bad: ["!", "-", "_", "\0", "é"],
});
