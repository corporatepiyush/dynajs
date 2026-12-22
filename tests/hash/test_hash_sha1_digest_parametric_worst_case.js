// covers: contract dyna:hash.sha1 dyna:hash.sha1Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-sha1-worst-case");
await detached(t, [H.sha1, H.sha1Hex]);
await t.run();
