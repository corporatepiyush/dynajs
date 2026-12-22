// covers: dyna:crypto.X509.generateSelfSigned
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:crypto";

const RSAK = M.RSA.generate(2048);

await hostile(suite("crypto-x509-generate-self-signed-args-worst-case"), M.X509.generateSelfSigned, () => [{ key: RSAK.privateKey, subject: "a.test", days: 1 }]);
