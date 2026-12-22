// covers: dyna:crypto.sha224Hex
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);

await hostile(suite("crypto-sha224-hex-args-worst-case"), M.sha224Hex, () => [msg()]);
