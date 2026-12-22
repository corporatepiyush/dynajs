// covers: contract dyna:hash.sha384 dyna:hash.sha384Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-sha384-parametric"), "sha384", H.sha384, H.sha384Hex);
