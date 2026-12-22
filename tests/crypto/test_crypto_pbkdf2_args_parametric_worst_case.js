// covers: dyna:crypto.pbkdf2
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

await hostile(suite("crypto-pbkdf2-args-worst-case"), M.pbkdf2, () => [{ hash: "sha256", password: "p", salt: "s", iterations: 3, length: 32 }]);
