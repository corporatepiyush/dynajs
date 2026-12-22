// covers: contract dyna:encoding.base58Encode dyna:encoding.base58Decode -- hostile and limit inputs
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecWorst } from "./codec_cases.js";

await codecWorst(suite("encoding-base58-worst-case"), {
    name: "base58", enc: E.base58Encode, dec: E.base58Decode, encInto: E.base58EncodeInto, decInto: E.base58DecodeInto,
    needEnc: (n) => Math.floor((n * 8) / 5) + 1, needDec: (s) => s.length, linear: false, zeros: true, bad: ["0", "O", "I", "l", "!", "\0", " "],
});
