// covers: dyna:crypto.ChaCha20Poly1305.open
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);
const K32 = () => new Uint8Array(32).fill(7);
const N12 = () => new Uint8Array(12).fill(3);
const chacha = new M.ChaCha20Poly1305(K32());

await damaged(suite("crypto-cha-cha20-poly1305-open-damage-worst-case"), (u) => chacha.open(N12(), u), chacha.seal(N12(), msg()), { name: "ChaCha20Poly1305.open" });
