// covers: dyna:crypto.AESGCM.open
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const K32 = () => new Uint8Array(32).fill(7);
const N12 = () => new Uint8Array(12).fill(3);
const gcm = new M.AESGCM(K32());

await damaged(suite("crypto-aesgcm-open-damage-worst-case"), (u) => gcm.open(N12(), u), gcm.seal(N12(), msg()), { name: "AESGCM.open" });
