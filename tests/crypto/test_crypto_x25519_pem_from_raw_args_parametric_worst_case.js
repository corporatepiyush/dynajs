// covers: dyna:crypto.x25519PemFromRaw
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const XK = M.x25519Generate();

await hostile(suite("crypto-x25519-pem-from-raw-args-worst-case"), M.x25519PemFromRaw, () => [{ publicKey: XK.publicKey.slice() }]);
