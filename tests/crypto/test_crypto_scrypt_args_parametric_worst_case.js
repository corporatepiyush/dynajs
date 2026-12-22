// covers: dyna:crypto.scrypt
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

await hostile(suite("crypto-scrypt-args-worst-case"), M.scrypt, () => ["password", "salt", { N: 16, r: 1, p: 1, keyLen: 32 }]);
