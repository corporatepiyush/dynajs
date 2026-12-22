// covers: contract dyna:hash.sha3_224 dyna:hash.sha3_224Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-sha3-224-parametric"), "sha3_224", H.sha3_224, H.sha3_224Hex);
