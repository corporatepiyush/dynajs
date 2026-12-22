// covers: dyna:crypto.jwtVerify
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

await hostile(suite("crypto-jwt-verify-args-worst-case"), M.jwtVerify, () => [M.jwtSign({ sub: "1" }, "secret"), "secret", { algorithms: ["HS256"] }]);
