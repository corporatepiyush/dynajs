// covers: dyna:crypto.hmac
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);

await hostile(suite("crypto-hmac-args-worst-case"), M.hmac, () => ["sha256", "key", msg()]);
