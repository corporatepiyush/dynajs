// covers: dyna:crypto.ed25519Sign
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const ED = M.ed25519Generate();

await hostile(suite("crypto-ed25519-sign-args-worst-case"), M.ed25519Sign, () => [ED.privateKey.slice(), msg()]);
