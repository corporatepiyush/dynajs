// covers: dyna:crypto.ECDSA.sign
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

const ECK = M.ECDSA.generate("P-256");

await damaged(suite("crypto-ecdsa-sign-damage-worst-case"), (u) => M.ECDSA.sign("SHA256", u, "m"), ECK.privateKey, { name: "ECDSA.sign" });
