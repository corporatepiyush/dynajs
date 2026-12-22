// covers: contract dyna:hash.blake3 dyna:hash.blake3Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { extendable } from "./digest_cases.js";

await extendable(suite("hash-blake3-parametric"), "blake3", H.blake3, H.blake3Hex);
