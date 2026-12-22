// covers: contract dyna:hash.sha224 dyna:hash.sha224Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-sha224-worst-case");
await detached(t, [H.sha224, H.sha224Hex]);
await t.run();
