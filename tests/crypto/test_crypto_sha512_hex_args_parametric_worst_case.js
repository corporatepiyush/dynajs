// covers: dyna:crypto.sha512Hex
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);

await hostile(suite("crypto-sha512-hex-args-worst-case"), M.sha512Hex, () => [msg()]);
