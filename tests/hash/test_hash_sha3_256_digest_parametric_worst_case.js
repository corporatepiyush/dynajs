// covers: contract dyna:hash.sha3_256 dyna:hash.sha3_256Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-sha3-256-worst-case");
await detached(t, [H.sha3_256, H.sha3_256Hex]);
await t.run();
