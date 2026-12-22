// covers: dyna:crypto.Bcrypt.hash
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

await hostile(suite("crypto-bcrypt-hash-args-worst-case"), M.Bcrypt.hash, () => ["password", 4]);
