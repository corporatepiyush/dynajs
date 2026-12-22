// covers: contract dyna:hash.sha3_256 dyna:hash.sha3_256Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-sha3-256-parametric"), "sha3_256", H.sha3_256, H.sha3_256Hex);
