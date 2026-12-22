// covers: contract dyna:encoding.hexEncode dyna:encoding.hexDecode -- hostile and limit inputs
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecWorst } from "./codec_cases.js";

await codecWorst(suite("encoding-hex-worst-case"), {
    name: "hex", enc: E.hexEncode, dec: E.hexDecode, encInto: E.hexEncodeInto, decInto: E.hexDecodeInto,
    needEnc: (n) => 2 * n, needDec: (s) => s.length / 2, linear: true, zeros: false,
});
