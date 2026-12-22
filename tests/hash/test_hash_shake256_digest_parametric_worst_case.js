// covers: contract dyna:hash.shake256 dyna:hash.shake256Hex -- hostile input and limits
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-shake256-worst-case");
await detached(t, [H.shake256, H.shake256Hex]);
await t.run();
