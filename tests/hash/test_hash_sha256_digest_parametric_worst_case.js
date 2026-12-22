// covers: contract dyna:hash.sha256 dyna:hash.sha256Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-sha256-worst-case");
await detached(t, [H.sha256, H.sha256Hex]);
await t.run();
