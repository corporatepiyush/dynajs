// covers: dyna:crypto.hkdf
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const K32 = () => new Uint8Array(32).fill(7);

await hostile(suite("crypto-hkdf-args-worst-case"), M.hkdf, () => [{ hash: "sha256", key: K32(), salt: "s", info: "i", length: 42 }]);
