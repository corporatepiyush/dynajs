// covers: contract dyna:hash.sha224 dyna:hash.sha224Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-sha224-parametric"), "sha224", H.sha224, H.sha224Hex);
