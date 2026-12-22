// covers: contract dyna:encoding.base32Encode dyna:encoding.base32Decode -- against saved vectors
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecBest } from "./codec_cases.js";

await codecBest(suite("encoding-base32-parametric"), {
    name: "base32", enc: E.base32Encode, dec: E.base32Decode, encInto: E.base32EncodeInto, decInto: E.base32DecodeInto,
    key: "b32", encCap: (n) => Math.floor((n + 4) / 5) * 8, decCap: (s) => (s.length / 8) * 5,
});
