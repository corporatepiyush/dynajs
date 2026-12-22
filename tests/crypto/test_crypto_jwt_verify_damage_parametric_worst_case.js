// covers: dyna:crypto.jwtVerify
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

await damaged(suite("crypto-jwt-verify-damage-worst-case"), (u) => M.jwtVerify(u, "secret", { algorithms: ["HS256"] }), M.jwtSign({ sub: "1", arr: [1, 2], s: "é" }, "secret"), { name: "jwtVerify" });
