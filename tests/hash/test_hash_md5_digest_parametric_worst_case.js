// covers: contract dyna:hash.md5 dyna:hash.md5Hex -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-md5-worst-case");
await detached(t, [H.md5, H.md5Hex]);
await t.run();
