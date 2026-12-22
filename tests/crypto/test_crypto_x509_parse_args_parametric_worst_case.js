// covers: dyna:crypto.X509.parse
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const CERT = M.X509.generateSelfSigned({ key: M.RSA.generate(2048).privateKey, subject: "t.test", days: 2 });

await hostile(suite("crypto-x509-parse-args-worst-case"), M.X509.parse, () => [CERT]);
