// covers: contract dyna:hash.blake2s dyna:hash.blake2sHex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { blake2 } from "./digest_cases.js";

await blake2(suite("hash-blake2s-parametric"), "blake2s", "b2slen", "skey", H.blake2s, H.blake2sHex);
