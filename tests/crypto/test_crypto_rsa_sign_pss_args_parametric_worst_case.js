// covers: dyna:crypto.RSA.signPSS
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const RSAK = M.RSA.generate(2048);

await hostile(suite("crypto-rsa-sign-pss-args-worst-case"), M.RSA.signPSS, () => ["SHA256", RSAK.privateKey, msg(), { saltLen: 32 }]);
