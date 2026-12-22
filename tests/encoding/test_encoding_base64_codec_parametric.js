// covers: contract dyna:encoding.base64Encode dyna:encoding.base64Decode -- against saved vectors
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecBest } from "./codec_cases.js";

await codecBest(suite("encoding-base64-parametric"), {
    name: "base64", enc: E.base64Encode, dec: E.base64Decode, encInto: E.base64EncodeInto, decInto: E.base64DecodeInto,
    key: "in", encCap: (n) => 4 * Math.ceil(n / 3), decCap: (s) => 3 * (s.length / 4),
});
