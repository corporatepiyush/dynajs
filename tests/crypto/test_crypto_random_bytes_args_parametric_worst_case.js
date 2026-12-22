// covers: dyna:crypto.randomBytes
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

await hostile(suite("crypto-random-bytes-args-worst-case"), M.randomBytes, () => [32]);
