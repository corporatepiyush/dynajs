// covers: contract dyna:hash.sha512 dyna:hash.sha512Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-sha512-worst-case");
await detached(t, [H.sha512, H.sha512Hex]);
await t.run();
