// covers: dyna:crypto.RSA
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const RSAK = M.RSA.generate(2048);

await hostile(suite("crypto-rsa-oaep-open-args-worst-case"), M.RSA.OAEP.open, () => [RSAK.privateKey, M.RSA.OAEP.seal(RSAK.publicKey, msg()), {}]);
