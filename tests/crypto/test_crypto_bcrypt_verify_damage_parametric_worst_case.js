// covers: dyna:crypto.Bcrypt.verify
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

await damaged(suite("crypto-bcrypt-verify-damage-worst-case"), (u) => M.Bcrypt.verify("password", u), await M.Bcrypt.hash("password", 4), { name: "Bcrypt.verify" });
