// covers: contract dyna:hash.shake128 dyna:hash.shake128Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { extendable } from "./digest_cases.js";

await extendable(suite("hash-shake128-parametric"), "shake128", H.shake128, H.shake128Hex);
