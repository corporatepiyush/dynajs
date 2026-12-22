// covers: contract dyna:encoding.base85Encode dyna:encoding.base85Decode -- hostile and limit inputs
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecWorst } from "./codec_cases.js";

await codecWorst(suite("encoding-base85-worst-case"), {
    name: "base85", enc: E.base85Encode, dec: E.base85Decode, encInto: E.base85EncodeInto, decInto: E.base85DecodeInto,
    needEnc: (n) => Math.floor((n + 3) / 4) * 5, needDec: (s) => 4 * s.length, linear: true, zeros: false, bad: ["v", "~", "{", "\0", "é"],
});
