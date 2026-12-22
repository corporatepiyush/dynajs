// covers: contract dyna:encoding.base58Encode dyna:encoding.base58Decode -- against saved vectors
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecBest } from "./codec_cases.js";

await codecBest(suite("encoding-base58-parametric"), {
    name: "base58", enc: E.base58Encode, dec: E.base58Decode, encInto: E.base58EncodeInto, decInto: E.base58DecodeInto,
    key: "b58", encCap: (n) => Math.floor((n * 8) / 5) + 1, decCap: (s) => s.length,
});
