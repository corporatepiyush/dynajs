// covers: contract dyna:hash.sha3_224 dyna:hash.sha3_224Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-sha3-224-worst-case");
await detached(t, [H.sha3_224, H.sha3_224Hex]);
await t.run();
