// covers: contract dyna:hash.shake256 dyna:hash.shake256Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { extendable } from "./digest_cases.js";

await extendable(suite("hash-shake256-parametric"), "shake256", H.shake256, H.shake256Hex);
