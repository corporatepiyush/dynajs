// covers: contract dyna:hash.sha3_384 dyna:hash.sha3_384Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-sha3-384-parametric"), "sha3_384", H.sha3_384, H.sha3_384Hex);
