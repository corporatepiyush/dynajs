// covers: contract dyna:hash.sha3_512 dyna:hash.sha3_512Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-sha3-512-worst-case");
await detached(t, [H.sha3_512, H.sha3_512Hex]);
await t.run();
