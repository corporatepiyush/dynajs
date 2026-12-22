// covers: contract dyna:encoding.base58CheckEncode dyna:encoding.base58CheckDecode -- against saved vectors
import * as E from "dyna:encoding";
import { suite } from "../lib/kit.js";
import { codecBest } from "./codec_cases.js";

await codecBest(suite("encoding-base58-check-parametric"), {
    name: "base58Check", enc: E.base58CheckEncode, dec: E.base58CheckDecode, encInto: E.base58CheckEncodeInto, decInto: E.base58CheckDecodeInto,
    key: "b58c", encCap: (n) => Math.floor(((n + 4) * 8) / 5) + 1, decCap: (s) => s.length,
});
