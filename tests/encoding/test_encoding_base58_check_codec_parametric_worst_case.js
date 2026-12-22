// covers: contract dyna:encoding.base58CheckEncode dyna:encoding.base58CheckDecode -- hostile and limit inputs
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecWorst } from "./codec_cases.js";

await codecWorst(suite("encoding-base58-check-worst-case"), {
    name: "base58Check", enc: E.base58CheckEncode, dec: E.base58CheckDecode, encInto: E.base58CheckEncodeInto, decInto: E.base58CheckDecodeInto,
    needEnc: (n) => Math.floor(((n + 4) * 8) / 5) + 1, needDec: (s) => s.length, linear: false, zeros: true, bad: ["0", "O", "I", "l", "!"],
});
