// covers: dyna:crypto.ed25519PemFromRaw
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const ED = M.ed25519Generate();

await hostile(suite("crypto-ed25519-pem-from-raw-args-worst-case"), M.ed25519PemFromRaw, () => [{ publicKey: ED.publicKey.slice() }]);
