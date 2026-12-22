// covers: contract dyna:hash.crc32 -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-crc32-worst-case");
await detached(t, [H.crc32]);
await t.run();
