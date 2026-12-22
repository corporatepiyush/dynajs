// covers: contract dyna:hash.sha512 dyna:hash.sha512Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-sha512-parametric"), "sha512", H.sha512, H.sha512Hex);
