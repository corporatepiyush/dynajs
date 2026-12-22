// covers: dyna:crypto.RSA.verifyPSS
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const RSAK = M.RSA.generate(2048);

await hostile(suite("crypto-rsa-verify-pss-args-worst-case"), M.RSA.verifyPSS, () => ["SHA256", RSAK.publicKey, msg(), M.RSA.signPSS("SHA256", RSAK.privateKey, msg()), {}]);
