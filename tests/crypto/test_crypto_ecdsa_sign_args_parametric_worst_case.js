// covers: dyna:crypto.ECDSA.sign
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const ECK = M.ECDSA.generate("P-256");

await hostile(suite("crypto-ecdsa-sign-args-worst-case"), M.ECDSA.sign, () => ["SHA256", ECK.privateKey, msg(), {}]);
