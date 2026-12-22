// covers: contract dyna:hash.keccak256 dyna:hash.keccak256Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-keccak256-worst-case");
await detached(t, [H.keccak256, H.keccak256Hex]);
await t.run();
