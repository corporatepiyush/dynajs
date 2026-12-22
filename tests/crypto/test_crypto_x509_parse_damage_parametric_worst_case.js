// covers: dyna:crypto.X509.parse
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:crypto";

const CERT = M.X509.generateSelfSigned({ key: M.RSA.generate(2048).privateKey, subject: "t.test", days: 2 });

await damaged(suite("crypto-x509-parse-damage-worst-case"), (u) => M.X509.parse(u), CERT, { name: "X509.parse" });
