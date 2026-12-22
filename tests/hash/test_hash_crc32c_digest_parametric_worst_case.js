// covers: contract dyna:hash.crc32c -- detached input
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached } from "./digest_cases.js";

const t = suite("hash-crc32c-worst-case");
await detached(t, [H.crc32c]);
await t.run();
