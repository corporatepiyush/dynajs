// covers: contract dyna:hash.sha256 dyna:hash.sha256Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-sha256-parametric"), "sha256", H.sha256, H.sha256Hex);
