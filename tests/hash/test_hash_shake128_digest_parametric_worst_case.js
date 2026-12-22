// covers: contract dyna:hash.shake128 dyna:hash.shake128Hex -- hostile input and limits
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-shake128-worst-case");
await detached(t, [H.shake128, H.shake128Hex]);
await t.run();
