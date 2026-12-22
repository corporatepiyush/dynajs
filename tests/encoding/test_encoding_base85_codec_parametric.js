// covers: contract dyna:encoding.base85Encode dyna:encoding.base85Decode -- against saved vectors
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecBest } from "./codec_cases.js";

await codecBest(suite("encoding-base85-parametric"), {
    name: "base85", enc: E.base85Encode, dec: E.base85Decode, encInto: E.base85EncodeInto, decInto: E.base85DecodeInto,
    key: "b85", encCap: (n) => Math.floor((n + 3) / 4) * 5, decCap: (s) => 4 * s.length,
});
