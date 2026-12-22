// covers: dyna:crypto.ed25519Verify
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const ED = M.ed25519Generate();

await hostile(suite("crypto-ed25519-verify-args-worst-case"), M.ed25519Verify, () => [ED.publicKey.slice(), msg(), M.ed25519Sign(ED.privateKey, msg())]);
