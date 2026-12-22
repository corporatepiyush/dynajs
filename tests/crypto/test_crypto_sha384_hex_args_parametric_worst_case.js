// covers: dyna:crypto.sha384Hex
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);

await hostile(suite("crypto-sha384-hex-args-worst-case"), M.sha384Hex, () => [msg()]);
