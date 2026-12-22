// covers: dyna:crypto.timingSafeEqual
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

await hostile(suite("crypto-timing-safe-equal-args-worst-case"), M.timingSafeEqual, () => ["abcd", "abce"]);
