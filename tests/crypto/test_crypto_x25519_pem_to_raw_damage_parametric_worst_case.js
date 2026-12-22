// covers: dyna:crypto.x25519PemToRaw
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

const XK = M.x25519Generate();

await damaged(suite("crypto-x25519-pem-to-raw-damage-worst-case"), (u) => M.x25519PemToRaw(u), M.x25519PemFromRaw({ publicKey: XK.publicKey }).publicKey, { name: "x25519PemToRaw" });
