// covers: contract dyna:hash.sha384 dyna:hash.sha384Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-sha384-worst-case");
await detached(t, [H.sha384, H.sha384Hex]);
await t.run();
