// covers: contract dyna:hash.blake2b dyna:hash.blake2bHex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { blake2 } from "./digest_cases.js";

await blake2(suite("hash-blake2b-parametric"), "blake2b", "b2len", "bkey", H.blake2b, H.blake2bHex);
