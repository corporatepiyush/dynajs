// covers: dyna:crypto.Bcrypt.verify
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

await hostile(suite("crypto-bcrypt-verify-args-worst-case"), M.Bcrypt.verify, async () => ["password", await M.Bcrypt.hash("password", 4)]);
