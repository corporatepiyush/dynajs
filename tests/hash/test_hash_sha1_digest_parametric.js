// covers: contract dyna:hash.sha1 dyna:hash.sha1Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-sha1-parametric"), "sha1", H.sha1, H.sha1Hex);
