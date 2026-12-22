// covers: dyna:crypto.jwtSign
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

await hostile(suite("crypto-jwt-sign-args-worst-case"), M.jwtSign, () => [{ sub: "1", n: 2 }, "secret", { alg: "HS256" }]);
