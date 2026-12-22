// covers: contract dyna:hash.keccak256 dyna:hash.keccak256Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-keccak256-parametric"), "keccak256", H.keccak256, H.keccak256Hex);
