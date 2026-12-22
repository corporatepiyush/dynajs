// covers: dyna:crypto.ed25519PemToRaw
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

const ED = M.ed25519Generate();

await damaged(suite("crypto-ed25519-pem-to-raw-damage-worst-case"), (u) => M.ed25519PemToRaw(u), M.ed25519PemFromRaw({ publicKey: ED.publicKey }).publicKey, { name: "ed25519PemToRaw" });
