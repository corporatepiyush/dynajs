// covers: dyna:crypto.ECDSA.verify
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const ECK = M.ECDSA.generate("P-256");

await hostile(suite("crypto-ecdsa-verify-args-worst-case"), M.ECDSA.verify, () => ["SHA256", ECK.publicKey, msg(), M.ECDSA.sign("SHA256", ECK.privateKey, msg()), {}]);
