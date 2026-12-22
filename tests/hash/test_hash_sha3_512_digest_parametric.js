// covers: contract dyna:hash.sha3_512 dyna:hash.sha3_512Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-sha3-512-parametric"), "sha3_512", H.sha3_512, H.sha3_512Hex);
