// covers: dyna:crypto.ECDH.derive
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

const ECK2 = M.ECDH.generate("P-256");

await damaged(suite("crypto-ecdh-derive-damage-worst-case"), (u) => M.ECDH.derive(u, ECK2.publicKey), ECK2.privateKey, { name: "ECDH.derive" });
