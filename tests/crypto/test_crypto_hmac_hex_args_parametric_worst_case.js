// covers: dyna:crypto.hmacHex
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const K32 = () => new Uint8Array(32).fill(7);

await hostile(suite("crypto-hmac-hex-args-worst-case"), M.hmacHex, () => ["sha256", K32(), msg()]);
