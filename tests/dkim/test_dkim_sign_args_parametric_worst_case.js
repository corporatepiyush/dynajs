// covers: dyna:dkim.sign
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:dkim";
import { ed25519Generate, ed25519PemFromRaw } from "dyna:crypto";

const MSG = "From: a@b.test\r\nTo: c@d.test\r\nSubject: s\r\nDate: Fri, 25 Dec 2026 10:00:00 +0000\r\n\r\nbody  line \r\n\r\n";
const KEYS = ed25519PemFromRaw(ed25519Generate());
const SIGN = () => ({ domain: "b.test", selector: "s1", privateKey: KEYS.privateKey, algorithm: "ed25519-sha256" });

await hostile(suite("dkim-sign-args-worst-case"), M.sign, () => [MSG, SIGN()]);
