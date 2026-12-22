// covers: dyna:crypto.Argon2id.hash
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

await hostile(suite("crypto-argon2id-hash-args-worst-case"), M.Argon2id.hash, () => ["password", "somesalt", { iterations: 1, memory: 64, parallelism: 1 }]);
