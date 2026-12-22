// covers: contract dyna:encoding.hexEncode dyna:encoding.hexDecode -- against saved vectors
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecBest } from "./codec_cases.js";

await codecBest(suite("encoding-hex-parametric"), {
    name: "hex", enc: E.hexEncode, dec: E.hexDecode, encInto: E.hexEncodeInto, decInto: E.hexDecodeInto,
    key: "hex", encCap: (n) => 2 * n, decCap: (s) => s.length / 2,
});
