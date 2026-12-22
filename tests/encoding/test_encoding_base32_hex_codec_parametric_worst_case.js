// covers: contract dyna:encoding.base32HexEncode dyna:encoding.base32HexDecode -- hostile and limit inputs
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecWorst } from "./codec_cases.js";

await codecWorst(suite("encoding-base32-hex-worst-case"), {
    name: "base32Hex", enc: E.base32HexEncode, dec: E.base32HexDecode, encInto: E.base32HexEncodeInto, decInto: E.base32HexDecodeInto,
    needEnc: (n) => Math.floor((n + 4) / 5) * 8, needDec: (s) => (s.length / 8) * 5, linear: true, zeros: false, bad: ["W", "Z", "!", "\0"],
});
