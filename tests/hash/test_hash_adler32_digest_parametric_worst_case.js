// covers: contract dyna:hash.adler32 -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-adler32-worst-case");
await detached(t, [H.adler32]);
await t.run();
