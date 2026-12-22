// covers: contract dyna:encoding.base32HexEncode dyna:encoding.base32HexDecode -- against saved vectors
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecBest } from "./codec_cases.js";

await codecBest(suite("encoding-base32-hex-parametric"), {
    name: "base32Hex", enc: E.base32HexEncode, dec: E.base32HexDecode, encInto: E.base32HexEncodeInto, decInto: E.base32HexDecodeInto,
    key: "b32h", encCap: (n) => Math.floor((n + 4) / 5) * 8, decCap: (s) => (s.length / 8) * 5,
});
