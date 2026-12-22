// covers: dyna:crypto.md5
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const msg = () => new Uint8Array(64).map((_, i) => i);

await hostile(suite("crypto-md5-args-worst-case"), M.md5, () => [msg()]);
