// covers: dyna:crypto.x25519Derive
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const XK = M.x25519Generate();

await hostile(suite("crypto-x25519-derive-args-worst-case"), M.x25519Derive, () => [XK.privateKey.slice(), XK.publicKey.slice()]);
