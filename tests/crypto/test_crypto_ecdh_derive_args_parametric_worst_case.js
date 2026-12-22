// covers: dyna:crypto.ECDH.derive
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const ECK2 = M.ECDH.generate("P-256");

await hostile(suite("crypto-ecdh-derive-args-worst-case"), M.ECDH.derive, () => [ECK2.privateKey, ECK2.publicKey]);
