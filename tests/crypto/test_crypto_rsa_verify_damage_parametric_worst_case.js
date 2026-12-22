// covers: dyna:crypto.RSA.verify
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

const RSAK = M.RSA.generate(2048);

await damaged(suite("crypto-rsa-verify-damage-worst-case"), (u) => M.RSA.verify("SHA256", u, "m", new Uint8Array(256)), RSAK.publicKey, { name: "RSA.verify" });
