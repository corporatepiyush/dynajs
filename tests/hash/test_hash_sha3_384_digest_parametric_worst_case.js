// covers: contract dyna:hash.sha3_384 dyna:hash.sha3_384Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-sha3-384-worst-case");
await detached(t, [H.sha3_384, H.sha3_384Hex]);
await t.run();
